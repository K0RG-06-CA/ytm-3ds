"""Built-in stream proxy — must match YTM-3DS v1.1.0 exactly.

Contract with the 3DS client:

* ``GET /health`` → ``200 {"ok": true, "service": "ytm-3ds-proxy"}``
* ``GET /stream/<videoId>`` with header ``X-Proxy-Token``:

  - ``videoId`` must match ``^[A-Za-z0-9_-]{6,16}$`` (else 400)
  - token compared in constant time (else 401)
  - **never** 301/302 — the 3DS download path disables redirects;
    success is always ``200`` with raw audio bytes and an exact
    ``Content-Length``
  - audio is extracted with ``yt-dlp`` format
    ``bestaudio[ext=webm]/bestaudio[acodec=opus]/bestaudio[ext=mp3]/bestaudio``
    behind a per-videoId lock and a disk cache
  - only WebM/Opus (``1A 45 DF A3``), Ogg (``OggS``), MP3
    (``ID3`` / ``0xFFE0`` frame sync) or WAV (``RIFF``) bytes are served,
    max 64 MB — raw M4A/AAC is rejected (415)
"""

from __future__ import annotations

import hmac
import json
import re
import shutil
import subprocess
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Callable, Optional
from urllib.parse import urlparse

VIDEO_ID_RE = re.compile(r"^[A-Za-z0-9_-]{6,16}$")
YTDLP_FORMAT = (
    "bestaudio[ext=webm]/bestaudio[acodec=opus]/"
    "bestaudio[ext=mp3]/bestaudio"
)
MAX_STREAM_BYTES = 64 * 1024 * 1024
SERVICE_NAME = "ytm-3ds-proxy"

AUDIO_SUFFIXES = {".webm", ".opus", ".ogg", ".mp3", ".wav"}
_CONTENT_TYPES = {
    "webm": "audio/webm",
    "ogg": "audio/ogg",
    "mp3": "audio/mpeg",
    "wav": "audio/wav",
}

LogCallback = Callable[[str], None]


class ProxyError(Exception):
    """Base proxy extraction error."""


class ExtractError(ProxyError):
    """yt-dlp failed or is unavailable."""


class UnsupportedAudioError(ProxyError):
    """Extracted bytes are not WebM/Ogg/MP3/WAV (e.g. raw M4A)."""


class StreamTooLargeError(ProxyError):
    """Extracted audio exceeds the 64 MB cap."""


# ---------------------------------------------------------------------------
# Audio validation
# ---------------------------------------------------------------------------

def sniff_audio_kind(data: bytes) -> Optional[str]:
    """Return ``webm|ogg|mp3|wav`` for supported magic bytes, else None."""
    if data[:4] == b"\x1a\x45\xdf\xa3":
        return "webm"
    if data[:4] == b"OggS":
        return "ogg"
    if data[:3] == b"ID3":
        return "mp3"
    if len(data) >= 2 and data[0] == 0xFF and (data[1] & 0xE0) == 0xE0:
        return "mp3"
    if data[:4] == b"RIFF":
        return "wav"
    return None


def validate_audio_file(path: Path) -> str:
    """Validate a file on disk; return its kind or raise."""
    size = path.stat().st_size
    if size <= 0:
        raise UnsupportedAudioError(f"empty audio file: {path.name}")
    if size > MAX_STREAM_BYTES:
        raise StreamTooLargeError(
            f"audio exceeds 64 MB cap ({size} bytes): {path.name}"
        )
    with path.open("rb") as fh:
        head = fh.read(12)
    kind = sniff_audio_kind(head)
    if kind is None:
        raise UnsupportedAudioError(
            f"unsupported audio container in {path.name} "
            "(expected WebM/Ogg/MP3/WAV; raw M4A/AAC not allowed)"
        )
    return kind


# ---------------------------------------------------------------------------
# yt-dlp plumbing
# ---------------------------------------------------------------------------

def ytdlp_command() -> Optional[list[str]]:
    """Command prefix for yt-dlp (module form preferred, else PATH)."""
    if shutil.which("yt-dlp"):
        # Prefer the plain executable: it carries its own interpreter and
        # supports `-U` self-update reliably.
        return ["yt-dlp"]
    try:
        import yt_dlp  # noqa: F401
    except ImportError:
        return None
    return [sys.executable, "-m", "yt_dlp"]


def yt_dlp_available() -> bool:
    return ytdlp_command() is not None


def get_yt_dlp_version(timeout: int = 20) -> str:
    cmd = ytdlp_command()
    if cmd is None:
        return "not installed"
    try:
        proc = subprocess.run(
            [*cmd, "--version"], capture_output=True, text=True,
            timeout=timeout, check=False,
        )
    except (OSError, subprocess.TimeoutExpired):
        return "unknown"
    version = proc.stdout.strip()
    return version or "unknown"


def update_yt_dlp(timeout: int = 300) -> str:
    """Self-update yt-dlp; return a short human-readable result."""
    cmd = ytdlp_command()
    if cmd is None:
        return "yt-dlp is not installed; run: pip install -U yt-dlp"
    try:
        proc = subprocess.run(
            [*cmd, "-U"], capture_output=True, text=True,
            timeout=timeout, check=False,
        )
    except (OSError, subprocess.TimeoutExpired) as exc:
        return f"update failed: {exc}"
    out = (proc.stdout or proc.stderr or "").strip().splitlines()
    tail = out[-1] if out else ""
    return tail or f"yt-dlp updated (exit {proc.returncode})"


# ---------------------------------------------------------------------------
# Extractor (per-videoId lock + disk cache)
# ---------------------------------------------------------------------------

class StreamExtractor:
    """Extract track audio with yt-dlp, cached on disk per videoId."""

    def __init__(self, cache_dir: Path, log: Optional[LogCallback] = None):
        self.cache_dir = Path(cache_dir)
        self.cache_dir.mkdir(parents=True, exist_ok=True)
        self._log = log or (lambda _msg: None)
        self._locks: dict[str, threading.Lock] = {}
        self._locks_guard = threading.Lock()

    def _lock_for(self, video_id: str) -> threading.Lock:
        with self._locks_guard:
            lock = self._locks.get(video_id)
            if lock is None:
                lock = threading.Lock()
                self._locks[video_id] = lock
            return lock

    def cached_path(self, video_id: str) -> Optional[Path]:
        for path in sorted(self.cache_dir.glob(f"{video_id}.*")):
            if path.suffix.lower() in AUDIO_SUFFIXES and path.is_file():
                try:
                    validate_audio_file(path)
                except ProxyError:
                    continue
                return path
        return None

    def extract(self, video_id: str) -> Path:
        """Return a cached/extracted audio file for ``video_id``."""
        if not VIDEO_ID_RE.match(video_id):
            raise ExtractError(f"invalid videoId: {video_id!r}")
        cached = self.cached_path(video_id)
        if cached is not None:
            return cached
        with self._lock_for(video_id):
            # Another thread may have filled the cache while we waited.
            cached = self.cached_path(video_id)
            if cached is not None:
                return cached
            return self._extract_uncached(video_id)

    def _extract_uncached(self, video_id: str) -> Path:
        cmd = ytdlp_command()
        if cmd is None:
            raise ExtractError(
                "yt-dlp is not installed; run: pip install -U yt-dlp"
            )
        url = f"https://music.youtube.com/watch?v={video_id}"
        template = str(self.cache_dir / f"{video_id}.%(ext)s")
        argv = [
            *cmd,
            "-f", YTDLP_FORMAT,
            "-o", template,
            "--no-playlist",
            "--restrict-filenames",
            url,
        ]
        self._log(f"extracting {video_id} with yt-dlp…")
        try:
            proc = subprocess.run(
                argv, capture_output=True, text=True, timeout=600, check=False,
            )
        except (OSError, subprocess.TimeoutExpired) as exc:
            raise ExtractError(f"yt-dlp failed to run: {exc}") from exc
        candidates = [
            p for p in sorted(self.cache_dir.glob(f"{video_id}.*"))
            if p.suffix.lower() in AUDIO_SUFFIXES and p.is_file()
        ]
        if proc.returncode != 0 or not candidates:
            detail = (proc.stderr or proc.stdout or "").strip().splitlines()
            tail = detail[-1] if detail else f"exit {proc.returncode}"
            raise ExtractError(f"yt-dlp extraction failed for {video_id}: {tail}")
        path = candidates[0]
        # Raises UnsupportedAudioError / StreamTooLargeError as needed.
        try:
            validate_audio_file(path)
        except ProxyError:
            path.unlink(missing_ok=True)
            raise
        return path

    # -- cache management ----------------------------------------------

    def cache_size_bytes(self) -> int:
        total = 0
        for path in self.cache_dir.iterdir():
            if path.is_file():
                total += path.stat().st_size
        return total

    def clear_cache(self) -> int:
        """Delete cached stream files; return freed byte count."""
        freed = 0
        for path in list(self.cache_dir.iterdir()):
            if path.is_file():
                freed += path.stat().st_size
                path.unlink(missing_ok=True)
        return freed


# ---------------------------------------------------------------------------
# HTTP server
# ---------------------------------------------------------------------------

def _make_handler(
    token: str,
    extractor: StreamExtractor,
    log: LogCallback,
):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"
        server_version = "YTM3DSProxy/1.1.0"

        # -- helpers ---------------------------------------------------

        def log_message(self, fmt: str, *args) -> None:  # noqa: A003
            log(f"{self.command} {self.path} — {fmt % args}")

        def _send_json(self, status: int, payload: dict) -> None:
            body = json.dumps(payload).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def _send_error_json(self, status: int, message: str) -> None:
            self._send_json(status, {"ok": False, "error": message})

        # -- routes ----------------------------------------------------

        def do_GET(self) -> None:  # noqa: N802
            path = urlparse(self.path).path
            if path == "/health":
                self._send_json(200, {"ok": True, "service": SERVICE_NAME})
                return
            match = re.fullmatch(r"/stream/([^/]+)", path)
            if match:
                self._handle_stream(match.group(1))
                return
            self._send_error_json(404, "not found")

        def _handle_stream(self, video_id: str) -> None:
            if not VIDEO_ID_RE.match(video_id):
                self._send_error_json(400, "invalid videoId")
                return
            provided = self.headers.get("X-Proxy-Token", "")
            if not hmac.compare_digest(provided, token):
                self._send_error_json(401, "invalid proxy token")
                return
            try:
                path = extractor.extract(video_id)
                kind = validate_audio_file(path)
                data = path.read_bytes()
            except UnsupportedAudioError as exc:
                self._send_error_json(415, str(exc))
                return
            except StreamTooLargeError as exc:
                self._send_error_json(413, str(exc))
                return
            except ExtractError as exc:
                self._send_error_json(502, str(exc))
                return
            except OSError as exc:
                self._send_error_json(502, f"cache read failed: {exc}")
                return
            # 200 only — never redirect (3DS download path disables them).
            self.send_response(200)
            self.send_header(
                "Content-Type", _CONTENT_TYPES.get(kind, "application/octet-stream")
            )
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            if self.command != "HEAD":
                self.wfile.write(data)

        def do_HEAD(self) -> None:  # noqa: N802
            self.do_GET()

    return Handler


class StreamProxy:
    """Start/stop wrapper around the proxy HTTP server."""

    def __init__(
        self,
        host: str = "0.0.0.0",
        port: int = 8787,
        token: str = "",
        cache_dir: Path | str = "cache",
        log: Optional[LogCallback] = None,
        extractor: Optional[StreamExtractor] = None,
    ):
        self.host = host
        self.port = port
        self.token = token
        self.log = log or (lambda _msg: None)
        self.extractor = extractor or StreamExtractor(Path(cache_dir), log=self.log)
        self._server: Optional[ThreadingHTTPServer] = None
        self._thread: Optional[threading.Thread] = None

    @property
    def is_running(self) -> bool:
        return self._server is not None

    @property
    def bound_port(self) -> int:
        if self._server is not None:
            return int(self._server.server_address[1])
        return self.port

    def proxy_url(self, lan_ip: str) -> str:
        return f"http://{lan_ip}:{self.bound_port}"

    def start(self) -> None:
        if self.is_running:
            return
        handler = _make_handler(self.token, self.extractor, self.log)
        server = ThreadingHTTPServer((self.host, self.port), handler)
        server.daemon_threads = True
        self._server = server
        self._thread = threading.Thread(
            target=server.serve_forever, name="ytm3ds-proxy", daemon=True
        )
        self._thread.start()
        self.log(f"proxy listening on {self.host}:{self.bound_port}")

    def stop(self) -> None:
        if self._server is None:
            return
        server, self._server = self._server, None
        server.shutdown()
        server.server_close()
        if self._thread is not None:
            self._thread.join(timeout=5)
            self._thread = None
        self.log("proxy stopped")

    # Cache pass-throughs (used by Tab 1).
    def cache_size_bytes(self) -> int:
        return self.extractor.cache_size_bytes()

    def clear_cache(self) -> int:
        return self.extractor.clear_cache()


# Backwards-friendly alias.
ProxyServer = StreamProxy

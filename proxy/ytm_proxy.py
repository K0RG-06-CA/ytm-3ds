#!/usr/bin/env python3
"""
YTM-3DS Self-Hosted Audio Proxy
-------------------------------
Runs on your PC, Raspberry Pi, or VPS so your Nintendo 3DS / 2DS can stream
YouTube Music audio reliably without needing a JS runtime or PO-Token VM on
the console.

Usage:
    python3 ytm_proxy.py --port 8787 --token my-secret-token
    python3 ytm_proxy.py --cookies-from-browser firefox
    python3 ytm_proxy.py --cookies cookies.txt
"""

import argparse
import glob
import hmac
import json
import os
import re
import secrets
import socket
import subprocess
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

VIDEO_ID_RE = re.compile(r"^[A-Za-z0-9_-]{6,16}$")

# Per-video lock so concurrent requests for the same track don't duplicate yt-dlp runs
_video_locks_guard = threading.Lock()
_video_locks: dict[str, threading.Lock] = {}


def get_video_lock(video_id: str) -> threading.Lock:
    with _video_locks_guard:
        lock = _video_locks.get(video_id)
        if lock is None:
            lock = threading.Lock()
            _video_locks[video_id] = lock
        return lock


def detect_lan_ip() -> str:
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.connect(("8.8.8.8", 80))
            return s.getsockname()[0]
    except Exception:
        return "127.0.0.1"


def find_cached_audio(cache_dir: str, video_id: str) -> str | None:
    for ext in ("webm", "opus", "ogg", "mp3"):
        p = os.path.join(cache_dir, f"{video_id}.{ext}")
        if os.path.isfile(p) and os.path.getsize(p) > 256:
            return p
    return None


def content_type_for(path: str) -> str:
    ext = os.path.splitext(path)[1].lower()
    if ext == ".webm":
        return "audio/webm"
    if ext in (".opus", ".ogg"):
        return "audio/ogg"
    if ext == ".mp3":
        return "audio/mpeg"
    return "application/octet-stream"


def fetch_audio_with_ytdlp(
    video_id: str,
    cache_dir: str,
    cookies_file: str | None,
    cookies_browser: str | None,
    ytdlp_bin: str,
) -> tuple[str | None, str]:
    existing = find_cached_audio(cache_dir, video_id)
    if existing:
        return existing, ""

    out_tpl = os.path.join(cache_dir, f"{video_id}.%(ext)s")
    url = f"https://music.youtube.com/watch?v={video_id}"

    # Prefer WebM/Opus (natively decoded by YTM-3DS) without transcoding; fall back to bestaudio
    cmd = [
        ytdlp_bin,
        "--no-playlist",
        "--no-part",
        "-f",
        "bestaudio[ext=webm]/bestaudio[acodec=opus]/bestaudio[ext=mp3]/bestaudio",
        "-o",
        out_tpl,
    ]
    if cookies_file:
        cmd += ["--cookies", cookies_file]
    elif cookies_browser:
        cmd += ["--cookies-from-browser", cookies_browser]
    cmd.append(url)

    try:
        proc = subprocess.run(
            cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            timeout=90,
        )
    except FileNotFoundError:
        return None, f"yt-dlp not found ({ytdlp_bin})"
    except subprocess.TimeoutExpired:
        return None, "yt-dlp timed out"
    except Exception as exc:
        return None, f"yt-dlp error: {exc}"

    found = find_cached_audio(cache_dir, video_id)
    if found:
        return found, ""

    # If yt-dlp downloaded a non-opus container (e.g. m4a), clean it up and report clearly
    for leftover in glob.glob(os.path.join(cache_dir, f"{video_id}.*")):
        try:
            os.remove(leftover)
        except OSError:
            pass

    err_tail = (proc.stderr or proc.stdout or "yt-dlp failed").strip().splitlines()
    msg = err_tail[-1] if err_tail else f"yt-dlp exit {proc.returncode}"
    return None, msg[:180]


class ProxyConfig:
    token: str = ""
    cache_dir: str = "cache"
    cookies_file: str | None = None
    cookies_browser: str | None = None
    ytdlp_bin: str = "yt-dlp"


class YtmProxyHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt: str, *args) -> None:
        sys.stderr.write(f"[ytm-proxy] {self.address_string()} - {fmt % args}\n")

    def _send_json(self, status: int, obj: dict) -> None:
        raw = json.dumps(obj).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(raw)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(raw)

    def _authorized(self) -> bool:
        expected = ProxyConfig.token
        if not expected:
            return False
        got = self.headers.get("X-Proxy-Token", "")
        return hmac.compare_digest(got, expected)

    def do_GET(self) -> None:
        path = self.path.split("?", 1)[0]

        if path == "/health":
            self._send_json(200, {"ok": True, "service": "ytm-3ds-proxy"})
            return

        if not self._authorized():
            self._send_json(401, {"error": "Unauthorized (invalid X-Proxy-Token)"})
            return

        if path.startswith("/stream/"):
            video_id = path[len("/stream/") :]
            if not VIDEO_ID_RE.match(video_id):
                self._send_json(400, {"error": "Invalid videoId"})
                return

            lock = get_video_lock(video_id)
            with lock:
                audio_path, err = fetch_audio_with_ytdlp(
                    video_id,
                    ProxyConfig.cache_dir,
                    ProxyConfig.cookies_file,
                    ProxyConfig.cookies_browser,
                    ProxyConfig.ytdlp_bin,
                )

            if not audio_path:
                self._send_json(502, {"error": err or "Stream extraction failed"})
                return

            try:
                size = os.path.getsize(audio_path)
                self.send_response(200)
                self.send_header("Content-Type", content_type_for(audio_path))
                self.send_header("Content-Length", str(size))
                self.send_header("Cache-Control", "no-store")
                self.send_header("Connection", "close")
                self.end_headers()
                with open(audio_path, "rb") as fp:
                    while True:
                        chunk = fp.read(32768)
                        if not chunk:
                            break
                        self.wfile.write(chunk)
            except (BrokenPipeError, ConnectionResetError):
                pass
            return

        self._send_json(404, {"error": "Not found"})


def main() -> None:
    parser = argparse.ArgumentParser(description="YTM-3DS Self-Hosted Audio Proxy")
    parser.add_argument("--host", default="0.0.0.0", help="Bind address (default: 0.0.0.0)")
    parser.add_argument("--port", type=int, default=int(os.environ.get("YTM_PROXY_PORT", "8787")), help="Port (default: 8787)")
    parser.add_argument("--token", default=os.environ.get("YTM_PROXY_TOKEN", ""), help="Shared secret token (X-Proxy-Token)")
    parser.add_argument("--cache-dir", default=os.environ.get("YTM_PROXY_CACHE", "cache"), help="Cache directory (default: ./cache)")
    parser.add_argument("--cookies", default=os.environ.get("YTM_PROXY_COOKIES"), help="Path to Netscape cookies.txt for yt-dlp")
    parser.add_argument("--cookies-from-browser", default=os.environ.get("YTM_PROXY_BROWSER"), help="Browser name for yt-dlp (e.g. firefox, chrome)")
    parser.add_argument("--yt-dlp", default=os.environ.get("YTM_PROXY_YTDLP", "yt-dlp"), help="Path to yt-dlp binary")
    args = parser.parse_args()

    token = args.token.strip() or secrets.token_urlsafe(12)
    os.makedirs(args.cache_dir, exist_ok=True)

    ProxyConfig.token = token
    ProxyConfig.cache_dir = os.path.abspath(args.cache_dir)
    ProxyConfig.cookies_file = args.cookies
    ProxyConfig.cookies_browser = args.cookies_from_browser
    ProxyConfig.ytdlp_bin = args.yt_dlp

    lan_ip = detect_lan_ip()
    print("=" * 60)
    print(" YTM-3DS Self-Hosted Audio Proxy")
    print("=" * 60)
    print(f" Proxy URL   : http://{lan_ip}:{args.port}")
    print(f" Proxy Token : {token}")
    print(f" Cache Dir   : {ProxyConfig.cache_dir}")
    print(" Enter the Proxy URL and Proxy Token in the YTM-3DS Wi-Fi")
    print(" Sign-In portal on your 3DS / 2DS.")
    print("=" * 60)
    sys.stdout.flush()

    server = ThreadingHTTPServer((args.host, args.port), YtmProxyHandler)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nShutting down proxy.")
    finally:
        server.server_close()


if __name__ == "__main__":
    main()

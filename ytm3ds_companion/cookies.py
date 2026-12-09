"""YouTube auth-cookie extraction for the 3DS login POST.

Only ``youtube.com`` / ``music.youtube.com`` auth cookies are kept, and
only these names (the set the 3DS client / Innertube layer needs):

``SAPISID``, ``__Secure-3PAPISID``, ``SID``, ``HSID``, ``SSID``,
``APISID``, ``LOGIN_INFO``, ``SIDCC``, ``SOCS``, ``CONSENT``

The resulting ``Cookie:`` header value is always under 64 KB; extra
cookies beyond the cap are dropped (never truncated mid-value).

Sources:

* ``cookies.txt`` — local Netscape-format file (parsed directly).
* ``Firefox`` — read-only copy of the profile ``cookies.sqlite``
  (stdlib ``sqlite3``), with a yt-dlp fallback.
* ``Chrome`` / ``Edge`` — via ``yt-dlp --cookies-from-browser``, which
  handles each browser's own cookie decryption.
"""

from __future__ import annotations

import os
import shutil
import sqlite3
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path
from typing import Optional

ALLOWED_COOKIE_NAMES = (
    "SAPISID",
    "__Secure-3PAPISID",
    "SID",
    "HSID",
    "SSID",
    "APISID",
    "LOGIN_INFO",
    "SIDCC",
    "SOCS",
    "CONSENT",
)
_ALLOWED_SET = frozenset(ALLOWED_COOKIE_NAMES)
_ALLOWED_DOMAINS = ("youtube.com", "music.youtube.com")
MAX_COOKIE_HEADER_BYTES = 64 * 1024

BROWSER_SOURCES = ("Firefox", "Chrome", "Edge")


class CookieError(Exception):
    """Cookie extraction failed in a user-fixable way."""


@dataclass(frozen=True)
class Cookie:
    domain: str
    name: str
    value: str


def is_allowed_domain(domain: str) -> bool:
    host = domain.lstrip(".").lower()
    return any(host == d or host.endswith("." + d) for d in _ALLOWED_DOMAINS)


def build_cookie_header(cookies: list[Cookie]) -> str:
    """Filter to allowed auth cookies and render ``name=value; …``.

    Order follows :data:`ALLOWED_COOKIE_NAMES` (most important first) so
    the 64 KB cap drops the least important cookies first.
    """
    by_name: dict[str, str] = {}
    for cookie in cookies:
        if cookie.name in _ALLOWED_SET and is_allowed_domain(cookie.domain):
            # Prefer the music.youtube.com value over a plain youtube.com one
            # only when the first is empty; otherwise keep the first seen.
            by_name.setdefault(cookie.name, cookie.value)

    parts: list[str] = []
    size = 0
    for name in ALLOWED_COOKIE_NAMES:
        value = by_name.get(name)
        if value is None:
            continue
        piece = f"{name}={value}"
        extra = len(piece.encode("utf-8")) + (2 if parts else 0)
        if size + extra > MAX_COOKIE_HEADER_BYTES:
            continue
        parts.append(piece)
        size += extra
    return "; ".join(parts)


def parse_cookies_txt(text: str) -> list[Cookie]:
    """Parse Netscape ``cookies.txt`` content."""
    cookies: list[Cookie] = []
    for line in text.splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        fields = line.split("\t")
        if len(fields) < 7:
            fields = line.split()
        if len(fields) < 7:
            continue
        domain, _flag, _path, _secure, _expiry, name, value = fields[:7]
        cookies.append(Cookie(domain=domain, name=name, value=value))
    return cookies


def load_cookies_txt(path: Path) -> str:
    """Read a local cookies.txt and return the filtered header value."""
    if not path.is_file():
        raise CookieError(f"cookies file not found: {path}")
    return build_cookie_header(parse_cookies_txt(path.read_text(encoding="utf-8", errors="replace")))


# -- Firefox (direct sqlite, stdlib only) -----------------------------------

def _firefox_profile_dirs() -> list[Path]:
    candidates: list[Path] = []
    appdata = os.environ.get("APPDATA")
    if sys.platform.startswith("win"):
        if appdata:
            candidates.append(Path(appdata) / "Mozilla" / "Firefox" / "Profiles")
    elif sys.platform == "darwin":
        candidates.append(Path.home() / "Library" / "Application Support" / "Firefox" / "Profiles")
    else:
        xdg = os.environ.get("XDG_CONFIG_HOME")
        base = Path(xdg) if xdg else Path.home() / ".config"
        candidates.append(base / "mozilla" / "firefox")
    return candidates


def firefox_cookie_header() -> str:
    """Extract allowed cookies from the first Firefox profile found."""
    placeholders = ",".join("?" * len(ALLOWED_COOKIE_NAMES))
    for profiles_dir in _firefox_profile_dirs():
        if not profiles_dir.is_dir():
            continue
        for db_path in sorted(profiles_dir.glob("*/cookies.sqlite")):
            header = _read_firefox_db(db_path, placeholders)
            if header:
                return header
    raise CookieError(
        "no YouTube cookies found in a Firefox profile; "
        "sign in to music.youtube.com in Firefox first"
    )


def _read_firefox_db(db_path: Path, placeholders: str) -> str:
    # Copy first: the live DB may be locked by Firefox.
    with tempfile.TemporaryDirectory(prefix="ytm3ds-") as tmp:
        copy = Path(tmp) / "cookies.sqlite"
        try:
            shutil.copy2(db_path, copy)
            for suffix in ("-wal", "-shm"):
                side = db_path.with_name(db_path.name + suffix)
                if side.is_file():
                    shutil.copy2(side, Path(str(copy) + suffix))
        except OSError as exc:
            raise CookieError(f"could not read Firefox cookies: {exc}") from exc
        try:
            conn = sqlite3.connect(f"file:{copy}?mode=ro", uri=True)
            try:
                rows = conn.execute(
                    "SELECT host, name, value FROM moz_cookies "
                    f"WHERE name IN ({placeholders})",
                    ALLOWED_COOKIE_NAMES,
                ).fetchall()
            finally:
                conn.close()
        except sqlite3.Error as exc:
            raise CookieError(f"could not read Firefox cookies: {exc}") from exc
    return build_cookie_header([Cookie(d, n, v) for d, n, v in rows])


# -- Browser sources via yt-dlp ----------------------------------------------

def browser_cookie_header(source: str) -> str:
    """Extract via ``yt-dlp --cookies-from-browser`` into a temp file."""
    from .proxy import ytdlp_command

    cmd = ytdlp_command()
    if cmd is None:
        if source == "Firefox":
            return firefox_cookie_header()
        raise CookieError(
            "yt-dlp is not installed (needed for Chrome/Edge cookies); "
            "run: pip install -U yt-dlp"
        )
    with tempfile.TemporaryDirectory(prefix="ytm3ds-") as tmp:
        cookies_file = Path(tmp) / "cookies.txt"
        argv = [
            *cmd,
            "--cookies-from-browser", source.lower(),
            "--cookies", str(cookies_file),
            "--skip-download",
            "--no-warnings",
            "https://music.youtube.com/",
        ]
        try:
            proc = subprocess.run(argv, capture_output=True, text=True, timeout=120, check=False)
        except (OSError, subprocess.TimeoutExpired) as exc:
            raise CookieError(f"browser cookie extraction failed: {exc}") from exc
        if not cookies_file.is_file():
            tail = (proc.stderr or proc.stdout or "").strip().splitlines()
            detail = tail[-1] if tail else f"exit {proc.returncode}"
            if source == "Firefox":
                try:
                    return firefox_cookie_header()
                except CookieError:
                    pass
            raise CookieError(f"could not read {source} cookies: {detail}")
        return build_cookie_header(
            parse_cookies_txt(cookies_file.read_text(encoding="utf-8", errors="replace"))
        )


def extract_cookie_header(
    source: str,
    cookies_txt_path: Optional[Path] = None,
) -> str:
    """Return the filtered ``Cookie:`` header value for ``source``."""
    if source == "cookies.txt":
        if cookies_txt_path is None:
            raise CookieError("choose a cookies.txt file first")
        header = load_cookies_txt(Path(cookies_txt_path))
    elif source == "Firefox":
        try:
            header = firefox_cookie_header()
        except CookieError:
            header = browser_cookie_header(source)
    elif source in BROWSER_SOURCES:
        header = browser_cookie_header(source)
    else:
        raise CookieError(f"unknown cookie source: {source!r}")
    if not header:
        raise CookieError(
            "no YouTube auth cookies found for this source; "
            "sign in to music.youtube.com in that browser first"
        )
    return header

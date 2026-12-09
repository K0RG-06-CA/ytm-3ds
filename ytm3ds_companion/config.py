"""Persistent user configuration.

Config lives in the OS application-data directory — never in ``System32``
and never in the repository root:

* Windows: ``%APPDATA%\\YTM-3DS Companion``
* macOS:   ``~/Library/Application Support/YTM-3DS Companion``
* Linux:   ``$XDG_CONFIG_HOME/ytm-3ds-companion`` (fallback ``~/.config/...``)

The stream-proxy token is generated once with
``secrets.token_urlsafe(16)`` and persisted, so the 3DS keeps working
across restarts without re-pairing.
"""

from __future__ import annotations

import json
import os
import secrets
import sys
from dataclasses import asdict, dataclass, field
from pathlib import Path

APP_DIR_NAME = "YTM-3DS Companion"
_LINUX_DIR_NAME = "ytm-3ds-companion"
DEFAULT_PORT = 8787
DEFAULT_COOKIE_SOURCE = "cookies.txt"
COOKIE_SOURCES = ("Firefox", "Chrome", "Edge", "cookies.txt")


def default_config_dir() -> Path:
    """Return the per-user config directory for this platform."""
    if sys.platform.startswith("win"):
        base = os.environ.get("APPDATA")
        if base:
            return Path(base) / APP_DIR_NAME
        return Path.home() / "AppData" / "Roaming" / APP_DIR_NAME
    if sys.platform == "darwin":
        return Path.home() / "Library" / "Application Support" / APP_DIR_NAME
    xdg = os.environ.get("XDG_CONFIG_HOME")
    if xdg:
        return Path(xdg) / _LINUX_DIR_NAME
    return Path.home() / ".config" / _LINUX_DIR_NAME


def generate_proxy_token() -> str:
    """Generate a fresh persistent proxy token."""
    return secrets.token_urlsafe(16)


@dataclass
class AppConfig:
    """User-editable settings, persisted as JSON in the config dir."""

    port: int = DEFAULT_PORT
    proxy_token: str = field(default_factory=generate_proxy_token)
    cookie_source: str = DEFAULT_COOKIE_SOURCE
    include_proxy: bool = True
    include_cookies: bool = True
    last_3ds_ip: str = ""
    download_folder: str = ""
    ui_theme: str = "win_vista"
    config_dir: Path = field(default_factory=default_config_dir)

    # -- paths ---------------------------------------------------------

    @property
    def config_path(self) -> Path:
        return self.config_dir / "config.json"

    @property
    def cache_dir(self) -> Path:
        """Disk cache for proxied streams (per-videoId files)."""
        return self.config_dir / "cache"

    # -- persistence ---------------------------------------------------

    def load(self) -> "AppConfig":
        """Load from disk if present; tolerate missing/corrupt files."""
        try:
            raw = self.config_path.read_text(encoding="utf-8")
            data = json.loads(raw)
        except (OSError, ValueError):
            return self
        if not isinstance(data, dict):
            return self
        if isinstance(data.get("port"), int) and 1 <= data["port"] <= 65535:
            self.port = data["port"]
        token = data.get("proxy_token")
        if isinstance(token, str) and token:
            self.proxy_token = token
        if data.get("cookie_source") in COOKIE_SOURCES:
            self.cookie_source = data["cookie_source"]
        if isinstance(data.get("include_proxy"), bool):
            self.include_proxy = data["include_proxy"]
        if isinstance(data.get("include_cookies"), bool):
            self.include_cookies = data["include_cookies"]
        if isinstance(data.get("last_3ds_ip"), str):
            self.last_3ds_ip = data["last_3ds_ip"]
        if isinstance(data.get("download_folder"), str):
            self.download_folder = data["download_folder"]
        if data.get("ui_theme") in ("win_vista", "metro"):
            self.ui_theme = data["ui_theme"]
        return self

    def save(self) -> Path:
        """Write config (token never leaves this file otherwise)."""
        self.config_dir.mkdir(parents=True, exist_ok=True)
        self.cache_dir.mkdir(parents=True, exist_ok=True)
        payload = {
            "port": self.port,
            "proxy_token": self.proxy_token,
            "cookie_source": self.cookie_source,
            "include_proxy": self.include_proxy,
            "include_cookies": self.include_cookies,
            "last_3ds_ip": self.last_3ds_ip,
            "download_folder": self.download_folder,
            "ui_theme": self.ui_theme,
        }
        path = self.config_path
        tmp = path.with_suffix(".tmp")
        tmp.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
        try:
            os.chmod(tmp, 0o600)
        except OSError:
            pass  # Windows: ACLs differ; best effort only.
        tmp.replace(path)
        return path

    def regenerate_token(self) -> str:
        self.proxy_token = generate_proxy_token()
        return self.proxy_token


def load_config(config_dir: Path | None = None) -> AppConfig:
    cfg = AppConfig(config_dir=config_dir or default_config_dir())
    return cfg.load()

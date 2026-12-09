"""Asset seam: every icon and background path lives here.

Supports both running from source and frozen PyInstaller builds
(via ``sys._MEIPASS``).
"""

from __future__ import annotations

import sys
from pathlib import Path


def _resolve_assets_dir() -> Path:
    meipass = getattr(sys, "_MEIPASS", None)
    if meipass:
        candidate = Path(meipass) / "assets"
        if candidate.is_dir():
            return candidate
    return Path(__file__).resolve().parents[2] / "assets"


ASSETS_DIR = _resolve_assets_dir()
ICONS_DIR = ASSETS_DIR / "icons"
BACKGROUNDS_DIR = ASSETS_DIR / "backgrounds"

ICON_NAMES = ("proxy", "connect", "sync", "play", "pause", "stop", "download")


def icon_path(name: str) -> Path | None:
    """Return the SVG path for ``name`` if it exists."""
    candidate = ICONS_DIR / f"{name}.svg"
    return candidate if candidate.is_file() else None


def icon_png_path(name: str) -> Path | None:
    """Return the raster PNG path for ``name`` (Tkinter-native) if it exists."""
    candidate = ICONS_DIR / f"{name}.png"
    return candidate if candidate.is_file() else None


def app_icon_png_path() -> Path | None:
    candidate = ICONS_DIR / "app_icon.png"
    return candidate if candidate.is_file() else None


def app_icon_ico_path() -> Path | None:
    candidate = ICONS_DIR / "app_icon.ico"
    return candidate if candidate.is_file() else None


def background_path(name: str = "aurora_header") -> Path | None:
    """Return a background image path (``.png`` preferred, else ``.jpg``/``.svg``)."""
    for ext in (".png", ".jpg", ".svg"):
        candidate = BACKGROUNDS_DIR / f"{name}{ext}"
        if candidate.is_file():
            return candidate
    return None

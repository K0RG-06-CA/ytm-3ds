"""Asset seam: every icon/background path lives here.

Phase 1 keeps plain placeholder SVGs (plus empty ``backgrounds/``) so the
Frutiger Aero pass can drop in Inkscape/POV-Ray artwork without touching
feature code. Tk 8.6 cannot render SVG natively, so :func:`icon_path`
only *locates* files; the GUI falls back to text labels for now.
"""

from __future__ import annotations

from pathlib import Path

# Repository/project-root assets folder (../../assets from this file).
ASSETS_DIR = Path(__file__).resolve().parents[2] / "assets"
ICONS_DIR = ASSETS_DIR / "icons"
BACKGROUNDS_DIR = ASSETS_DIR / "backgrounds"

ICON_NAMES = ("proxy", "connect", "sync", "play", "pause", "stop", "download")


def icon_path(name: str) -> Path | None:
    """Return the SVG path for ``name`` if it exists."""
    candidate = ICONS_DIR / f"{name}.svg"
    return candidate if candidate.is_file() else None


def background_path(name: str = "main") -> Path | None:
    """Return a background image path (``.png`` preferred, else ``.svg``)."""
    for ext in (".png", ".jpg", ".svg"):
        candidate = BACKGROUNDS_DIR / f"{name}{ext}"
        if candidate.is_file():
            return candidate
    return None

"""Theme layer — the ONLY place visual values may live.

Phase 1 ships a minimal Metro-clean look. The planned Frutiger Aero /
Windows Vista pass (POV-Ray renders, Inkscape SVGs, ImageMagick textures)
changes values in this module and files under ``assets/`` only; feature
code must never hardcode colors or styles inline.

Convention: feature code reads ``COLORS`` / ``FONTS`` / ``SIZES`` or the
named ttk styles registered by :func:`apply_theme`.
"""

from __future__ import annotations

import tkinter as tk
from tkinter import ttk

ACCENT = "#1BA1E2"  # Metro blue (Phase 1)

COLORS = {
    "window_bg": "#F2F2F2",
    "panel_bg": "#FFFFFF",
    "fg": "#1F1F1F",
    "fg_muted": "#5A5A5A",
    "accent": ACCENT,
    "accent_hover": "#1593CC",
    "danger": "#C0392B",
    "success": "#1E8A4C",
    "border": "#D6D6D6",
    "entry_bg": "#FFFFFF",
    "log_bg": "#FFFFFF",
    "tab_active_bg": "#FFFFFF",
    "tab_inactive_bg": "#E6E6E6",
    # Aero seam: Vista glass tints, unused in Phase 1.
    "glass_tint": "#9FC7E8",
    "glass_highlight": "#EAF6FF",
}

FONTS = {
    "family": "Segoe UI",  # Him / Windows; falls back gracefully elsewhere.
    "title": ("Segoe UI", 16, "bold"),
    "heading": ("Segoe UI", 11, "bold"),
    "body": ("Segoe UI", 10),
    "small": ("Segoe UI", 9),
    "mono": ("Consolas", 9),
}

SIZES = {
    "window_min": (880, 560),
    "window_default": (1020, 640),
    "pad": 12,
    "pad_small": 6,
    "entry_width": 34,
    "log_height": 10,
    "track_list_height": 10,
}


def apply_theme(root: tk.Tk) -> ttk.Style:
    """Register all named ttk styles. Call once at startup."""
    style = ttk.Style(root)
    try:
        style.theme_use("clam")  # predictable cross-platform base
    except tk.TclError:
        pass

    style.configure(".", background=COLORS["window_bg"], foreground=COLORS["fg"],
                    font=FONTS["body"], bordercolor=COLORS["border"])
    style.configure("TFrame", background=COLORS["window_bg"])
    style.configure("Panel.TFrame", background=COLORS["panel_bg"])
    style.configure("TLabel", background=COLORS["window_bg"], foreground=COLORS["fg"])
    style.configure("Muted.TLabel", background=COLORS["window_bg"],
                    foreground=COLORS["fg_muted"], font=FONTS["small"])
    style.configure("Title.TLabel", background=COLORS["window_bg"],
                    font=FONTS["title"])
    style.configure("Heading.TLabel", background=COLORS["window_bg"],
                    font=FONTS["heading"])
    style.configure("TEntry", fieldbackground=COLORS["entry_bg"],
                    bordercolor=COLORS["border"], padding=4)
    style.configure("TButton", padding=(12, 5), bordercolor=COLORS["border"])
    style.configure("Accent.TButton", padding=(14, 6))
    style.map("Accent.TButton", foreground=[("active", "#FFFFFF")],
              background=[("active", COLORS["accent_hover"])])
    style.configure("TNotebook", background=COLORS["window_bg"],
                    bordercolor=COLORS["border"], tabmargins=(0, 4, 0, 0))
    style.configure("TNotebook.Tab", padding=(18, 7), font=FONTS["body"],
                    background=COLORS["tab_inactive_bg"])
    style.map("TNotebook.Tab",
              background=[("selected", COLORS["tab_active_bg"])],
              foreground=[("selected", COLORS["fg"])])
    style.configure("TCheckbutton", background=COLORS["window_bg"],
                    foreground=COLORS["fg"], font=FONTS["body"])
    style.configure("TCombobox", padding=3)
    style.configure("Horizontal.TScale", background=COLORS["window_bg"])
    style.configure("TListbox", fieldbackground=COLORS["panel_bg"],
                    bordercolor=COLORS["border"], font=FONTS["body"])
    return style

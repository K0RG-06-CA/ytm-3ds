"""Theme layer — Win Vista (Frutiger Aero) + Metro live toggle.

All visual tokens live here; feature code reads ``COLORS`` / ``FONTS`` / ``SIZES``
or named ``ttk`` styles registered by :func:`apply_theme`.
"""

from __future__ import annotations

import tkinter as tk
from tkinter import ttk

UI_THEMES = ("win_vista", "metro")

THEMES: dict[str, dict[str, str]] = {
    "win_vista": {
        "window_bg": "#E6F1FA",
        "panel_bg": "#F7FBFF",
        "fg": "#0E2438",
        "fg_muted": "#3D5A75",
        "accent": "#0C72C8",
        "accent_hover": "#095CA3",
        "danger": "#C0392B",
        "success": "#0E7A3E",
        "border": "#8AAFD4",
        "entry_bg": "#FFFFFF",
        "log_bg": "#FBFDFF",
        "tab_active_bg": "#F7FBFF",
        "tab_inactive_bg": "#CFE3F5",
        "glass_tint": "#9FC7E8",
        "glass_highlight": "#EAF6FF",
        "header_bg": "#0B4F8A",
        "header_fg": "#FFFFFF",
        "header_sub_fg": "#D8EEFF",
    },
    "metro": {
        "window_bg": "#F2F2F2",
        "panel_bg": "#FFFFFF",
        "fg": "#1F1F1F",
        "fg_muted": "#5A5A5A",
        "accent": "#1BA1E2",
        "accent_hover": "#1593CC",
        "danger": "#C0392B",
        "success": "#1E8A4C",
        "border": "#D6D6D6",
        "entry_bg": "#FFFFFF",
        "log_bg": "#FFFFFF",
        "tab_active_bg": "#FFFFFF",
        "tab_inactive_bg": "#E6E6E6",
        "glass_tint": "#9FC7E8",
        "glass_highlight": "#EAF6FF",
        "header_bg": "#1F1F1F",
        "header_fg": "#FFFFFF",
        "header_sub_fg": "#CCCCCC",
    },
}

ACCENT = THEMES["win_vista"]["accent"]
COLORS: dict[str, str] = dict(THEMES["win_vista"])

FONTS = {
    "family": "Segoe UI",
    "title": ("Segoe UI", 16, "bold"),
    "heading": ("Segoe UI", 10, "bold"),
    "body": ("Segoe UI", 10),
    "small": ("Segoe UI", 9),
    "mono": ("Consolas", 9),
}

SIZES = {
    "window_min": (880, 580),
    "window_default": (1020, 660),
    "header_height": 74,
    "pad": 12,
    "pad_small": 6,
    "entry_width": 34,
    "log_height": 10,
    "track_list_height": 10,
}


def apply_theme(root: tk.Tk, theme_name: str = "win_vista") -> ttk.Style:
    """Register/update all named ttk styles for ``theme_name`` (``win_vista`` or ``metro``)."""
    name = theme_name if theme_name in THEMES else "win_vista"
    COLORS.clear()
    COLORS.update(THEMES[name])

    root.configure(bg=COLORS["window_bg"])
    style = ttk.Style(root)
    try:
        style.theme_use("clam")
    except tk.TclError:
        pass

    style.configure(".", background=COLORS["window_bg"], foreground=COLORS["fg"],
                    font=FONTS["body"], bordercolor=COLORS["border"])
    style.configure("TFrame", background=COLORS["window_bg"])
    style.configure("Panel.TFrame", background=COLORS["panel_bg"],
                    bordercolor=COLORS["border"], relief="solid")
    style.configure("TLabel", background=COLORS["window_bg"], foreground=COLORS["fg"])
    style.configure("Muted.TLabel", background=COLORS["window_bg"],
                    foreground=COLORS["fg_muted"], font=FONTS["small"])
    style.configure("Title.TLabel", background=COLORS["window_bg"],
                    foreground=COLORS["fg"], font=FONTS["title"])
    style.configure("Heading.TLabel", background=COLORS["window_bg"],
                    foreground=COLORS["accent"] if name == "win_vista" else COLORS["fg"],
                    font=FONTS["heading"])
    style.configure("TEntry", fieldbackground=COLORS["entry_bg"],
                    foreground=COLORS["fg"], bordercolor=COLORS["border"], padding=4)
    style.configure("TButton", padding=(11, 5), background=COLORS["tab_inactive_bg"],
                    foreground=COLORS["fg"], bordercolor=COLORS["border"])
    style.map("TButton",
              background=[("active", COLORS["glass_highlight"] if name == "win_vista" else COLORS["tab_active_bg"])])
    style.configure("Accent.TButton", padding=(14, 6), background=COLORS["accent"],
                    foreground="#FFFFFF", bordercolor=COLORS["accent_hover"])
    style.map("Accent.TButton",
              foreground=[("active", "#FFFFFF"), ("!disabled", "#FFFFFF")],
              background=[("active", COLORS["accent_hover"]), ("!disabled", COLORS["accent"])])
    style.configure("TNotebook", background=COLORS["window_bg"],
                    bordercolor=COLORS["border"], tabmargins=(0, 4, 0, 0))
    style.configure("TNotebook.Tab", padding=(16, 7), font=FONTS["body"],
                    background=COLORS["tab_inactive_bg"], foreground=COLORS["fg"])
    style.map("TNotebook.Tab",
              background=[("selected", COLORS["tab_active_bg"])],
              foreground=[("selected", COLORS["accent"] if name == "win_vista" else COLORS["fg"])])
    style.configure("TCheckbutton", background=COLORS["window_bg"],
                    foreground=COLORS["fg"], font=FONTS["body"])
    style.configure("TCombobox", fieldbackground=COLORS["entry_bg"], padding=3)
    style.configure("Horizontal.TScale", background=COLORS["window_bg"])
    return style

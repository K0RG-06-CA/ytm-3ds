"""Desktop app shell — 3 tabs with Win Vista (Frutiger Aero) + Metro themes.

Tabs: **Stream Proxy** · **Connect 3DS** · **SD Sync & Player**.

All visual values come from :mod:`ytm3ds_companion.theme`; all icon
paths from :mod:`ytm3ds_companion.theme.assets`. Feature code in this
file contains widgets and wiring only — no hardcoded colors/styles.

Run from source::

    pip install yt-dlp          # extraction + browser cookies
    pip install pygame          # optional: PC preview playback
    python -m ytm3ds_companion
"""

from __future__ import annotations

import queue
import sys
import threading
import tkinter as tk
from pathlib import Path
from tkinter import filedialog, messagebox, ttk

from .config import COOKIE_SOURCES, AppConfig, load_config
from .connect3ds import send_connect
from .cookies import extract_cookie_header
from .downloader import download_tracks
from .network import detect_lan_ip
from .player import PreviewPlayer, PlayerUnavailableError, list_audio_files
from .proxy import StreamProxy, get_yt_dlp_version, update_yt_dlp
from .theme import COLORS, FONTS, SIZES, apply_theme
from .theme.assets import (
    ICON_NAMES,
    app_icon_ico_path,
    app_icon_png_path,
    background_path,
    icon_png_path,
)


def _format_time(seconds: float) -> str:
    seconds = max(0, int(seconds))
    return f"{seconds // 60}:{seconds % 60:02d}"


def _format_bytes(n: int) -> str:
    size = float(n)
    for unit in ("B", "KB", "MB", "GB"):
        if size < 1024 or unit == "GB":
            return f"{size:.1f} {unit}" if unit != "B" else f"{int(size)} B"
        size /= 1024
    return f"{size:.1f} GB"  # pragma: no cover


class CompanionApp(tk.Tk):
    def __init__(self, config: AppConfig):
        super().__init__()
        self.config = config
        self.title("YTM-3DS Companion")
        self.minsize(*SIZES["window_min"])
        self.geometry(f"{SIZES['window_default'][0]}x{SIZES['window_default'][1]}")

        apply_theme(self, config.ui_theme)
        self._icons: dict[str, tk.PhotoImage] = {}
        self._app_icon_img: tk.PhotoImage | None = None
        self._aurora_img: tk.PhotoImage | None = None
        self._load_assets()

        self._events: queue.SimpleQueue = queue.SimpleQueue()
        self._lan_ip = detect_lan_ip()
        self.player = PreviewPlayer()
        self.proxy = StreamProxy(
            host="0.0.0.0",
            port=config.port,
            token=config.proxy_token,
            cache_dir=config.cache_dir,
            log=lambda msg: self._events.put(("proxy_log", msg)),
        )

        # -- shared vars -------------------------------------------------
        self.port_var = tk.StringVar(value=str(config.port))
        self.token_var = tk.StringVar(value=config.proxy_token)
        self.proxy_status_var = tk.StringVar(value="stopped")
        self.lan_var = tk.StringVar(value=self._lan_ip)
        self.proxy_url_var = tk.StringVar(
            value=f"http://{self._lan_ip}:{config.port}"
        )
        self.cache_size_var = tk.StringVar(value="—")
        self.ytdlp_version_var = tk.StringVar(value="…")

        self.ip_var = tk.StringVar(value=config.last_3ds_ip)
        self.pin_var = tk.StringVar()
        self.include_proxy_var = tk.BooleanVar(value=config.include_proxy)
        self.include_cookies_var = tk.BooleanVar(value=config.include_cookies)
        self.cookie_source_var = tk.StringVar(value=config.cookie_source)
        self.cookies_file_var = tk.StringVar()
        self.connect_status_var = tk.StringVar(value="")

        default_folder = config.download_folder or str(
            config.config_dir / "downloads"
        )
        self.folder_var = tk.StringVar(value=default_folder)
        self.url_var = tk.StringVar()
        self.sync_status_var = tk.StringVar(value="")
        self.seek_var = tk.DoubleVar(value=0.0)
        self.volume_var = tk.DoubleVar(value=self.player.volume * 100)
        self.time_var = tk.StringVar(value="0:00 / –:––")
        self.player_status_var = tk.StringVar(
            value="" if self.player.backend_available
            else ("pygame not installed — preview playback unavailable "
                  "(pip install pygame)")
        )

        self._build_ui()
        self.protocol("WM_DELETE_WINDOW", self._on_close)
        self._refresh_cache_size()
        self._refresh_ytdlp_version()
        self._refresh_tracks()
        self.after(120, self._poll_events)
        self.after(250, self._poll_player)

    # ------------------------------------------------------------------
    # Assets & theme switching
    # ------------------------------------------------------------------

    def _load_assets(self) -> None:
        png_icon = app_icon_png_path()
        if png_icon is not None:
            try:
                self._app_icon_img = tk.PhotoImage(file=str(png_icon))
                self.iconphoto(True, self._app_icon_img)
            except tk.TclError:
                self._app_icon_img = None
        if sys.platform == "win32":
            ico_icon = app_icon_ico_path()
            if ico_icon is not None:
                try:
                    self.iconbitmap(default=str(ico_icon))
                except tk.TclError:
                    pass
        aurora = background_path("aurora_header")
        if aurora is not None and aurora.suffix.lower() == ".png":
            try:
                self._aurora_img = tk.PhotoImage(file=str(aurora))
            except tk.TclError:
                self._aurora_img = None
        for name in ICON_NAMES:
            path = icon_png_path(name)
            if path is not None:
                try:
                    self._icons[name] = tk.PhotoImage(file=str(path))
                except tk.TclError:
                    pass

    def _theme_button_label(self) -> str:
        return "Theme: Win Vista" if self.config.ui_theme == "win_vista" else "Theme: Metro"

    def _toggle_theme(self) -> None:
        self.config.ui_theme = (
            "metro" if self.config.ui_theme == "win_vista" else "win_vista"
        )
        try:
            self.config.save()
        except OSError:
            pass
        apply_theme(self, self.config.ui_theme)
        self._log_text.configure(bg=COLORS["log_bg"], fg=COLORS["fg"])
        self._track_list.configure(
            bg=COLORS["panel_bg"],
            fg=COLORS["fg"],
            selectbackground=COLORS["accent"],
            selectforeground="#FFFFFF",
        )
        self._theme_btn.configure(text=self._theme_button_label())
        self._redraw_header()

    def _redraw_header(self, _event: tk.Event | None = None) -> None:
        canvas = self._header_canvas
        width = max(canvas.winfo_width(), SIZES["window_min"][0])
        height = SIZES["header_height"]
        canvas.delete("all")
        canvas.configure(bg=COLORS["header_bg"])

        is_vista = self.config.ui_theme == "win_vista"
        if is_vista and self._aurora_img is not None:
            canvas.create_image(0, 0, anchor="nw", image=self._aurora_img)
            canvas.create_line(0, height - 2, width, height - 2, fill=COLORS["glass_highlight"])
            canvas.create_line(0, height - 1, width, height - 1, fill=COLORS["border"])
        else:
            canvas.create_rectangle(0, 0, width, height, fill=COLORS["header_bg"], outline="")
            canvas.create_line(0, height - 1, width, height - 1, fill=COLORS["accent"], width=2)

        text_x = 18
        if self._app_icon_img is not None:
            canvas.create_image(16, height // 2, anchor="w", image=self._app_icon_img)
            text_x = 76

        if is_vista:
            canvas.create_text(
                text_x + 1, 27, anchor="w", text="YTM-3DS Companion",
                fill="#06223C", font=FONTS["title"],
            )
        canvas.create_text(
            text_x, 26, anchor="w", text="YTM-3DS Companion",
            fill=COLORS["header_fg"], font=FONTS["title"],
        )
        canvas.create_text(
            text_x, 52, anchor="w",
            text="Stream Proxy · Connect 3DS · Offline SD Sync & Player",
            fill=COLORS["header_sub_fg"], font=FONTS["small"],
        )
        canvas.create_window(
            width - 16, height // 2, anchor="e", window=self._theme_btn
        )

    # ------------------------------------------------------------------
    # UI construction
    # ------------------------------------------------------------------

    def _build_ui(self) -> None:
        self._header_canvas = tk.Canvas(
            self,
            height=SIZES["header_height"],
            highlightthickness=0,
            bd=0,
            bg=COLORS["header_bg"],
        )
        self._header_canvas.pack(fill="x")
        self._theme_btn = ttk.Button(
            self._header_canvas,
            text=self._theme_button_label(),
            command=self._toggle_theme,
        )
        self._header_canvas.bind("<Configure>", self._redraw_header)
        self._redraw_header()

        notebook = ttk.Notebook(self)
        notebook.pack(fill="both", expand=True, padx=SIZES["pad"],
                      pady=(SIZES["pad_small"], SIZES["pad"]))

        proxy_tab = ttk.Frame(notebook, padding=SIZES["pad"])
        connect_tab = ttk.Frame(notebook, padding=SIZES["pad"])
        sync_tab = ttk.Frame(notebook, padding=SIZES["pad"])
        notebook.add(
            proxy_tab, text=" Stream Proxy",
            image=self._icons.get("proxy", ""), compound="left",
        )
        notebook.add(
            connect_tab, text=" Connect 3DS",
            image=self._icons.get("connect", ""), compound="left",
        )
        notebook.add(
            sync_tab, text=" SD Sync & Player",
            image=self._icons.get("sync", ""), compound="left",
        )

        self._build_proxy_tab(proxy_tab)
        self._build_connect_tab(connect_tab)
        self._build_sync_tab(sync_tab)

    # -- Tab 1: Stream Proxy --------------------------------------------

    def _build_proxy_tab(self, tab: ttk.Frame) -> None:
        row = ttk.Frame(tab)
        row.pack(fill="x", pady=(0, SIZES["pad_small"]))
        ttk.Label(row, text="Status:", style="Heading.TLabel").pack(side="left")
        ttk.Label(row, textvariable=self.proxy_status_var).pack(side="left", padx=6)
        self._proxy_toggle_btn = ttk.Button(
            row, text="Start Proxy", style="Accent.TButton",
            command=self._toggle_proxy,
        )
        self._proxy_toggle_btn.pack(side="left", padx=10)

        grid = ttk.Frame(tab)
        grid.pack(fill="x", pady=(0, SIZES["pad_small"]))
        ttk.Label(grid, text="Port").grid(row=0, column=0, sticky="w", padx=4, pady=3)
        ttk.Entry(grid, textvariable=self.port_var, width=10).grid(row=0, column=1, sticky="w", padx=4, pady=3)
        ttk.Label(grid, text="LAN IPv4").grid(row=1, column=0, sticky="w", padx=4, pady=3)
        ttk.Entry(grid, textvariable=self.lan_var, width=22).grid(row=1, column=1, sticky="w", padx=4, pady=3)
        ttk.Button(grid, text="Re-detect", command=self._redetect_lan).grid(row=1, column=2, sticky="w", padx=4)
        ttk.Label(grid, text="Proxy URL").grid(row=2, column=0, sticky="w", padx=4, pady=3)
        ttk.Entry(grid, textvariable=self.proxy_url_var, width=42).grid(row=2, column=1, columnspan=2, sticky="w", padx=4, pady=3)
        ttk.Label(grid, text="Proxy token").grid(row=3, column=0, sticky="w", padx=4, pady=3)
        ttk.Entry(grid, textvariable=self.token_var, width=42, show="*").grid(row=3, column=1, sticky="w", padx=4, pady=3)
        ttk.Button(grid, text="Regenerate", command=self._regenerate_token).grid(row=3, column=2, sticky="w", padx=4)

        tools = ttk.Frame(tab)
        tools.pack(fill="x", pady=(0, SIZES["pad_small"]))
        ttk.Label(tools, text="yt-dlp:").pack(side="left")
        ttk.Label(tools, textvariable=self.ytdlp_version_var).pack(side="left", padx=6)
        ttk.Button(tools, text="Update yt-dlp", command=self._update_ytdlp).pack(side="left", padx=6)
        ttk.Label(tools, text="Cache:").pack(side="left", padx=(16, 0))
        ttk.Label(tools, textvariable=self.cache_size_var).pack(side="left", padx=6)
        ttk.Button(tools, text="Refresh", command=self._refresh_cache_size).pack(side="left", padx=4)
        ttk.Button(tools, text="Clear Cache", command=self._clear_cache).pack(side="left", padx=4)

        ttk.Label(tab, text="Live request log", style="Heading.TLabel").pack(anchor="w")
        self._log_text = tk.Text(
            tab, height=SIZES["log_height"], wrap="word",
            bg=COLORS["log_bg"], fg=COLORS["fg"],
            relief="solid", borderwidth=1, font=FONTS["mono"],
        )
        self._log_text.pack(fill="both", expand=True, pady=(4, 0))
        self._log_text.configure(state="disabled")

    # -- Tab 2: Connect 3DS ----------------------------------------------

    def _build_connect_tab(self, tab: ttk.Frame) -> None:
        grid = ttk.Frame(tab)
        grid.pack(fill="x", pady=(0, SIZES["pad_small"]))
        ttk.Label(grid, text="3DS IP address").grid(row=0, column=0, sticky="w", padx=4, pady=4)
        ttk.Entry(grid, textvariable=self.ip_var, width=22).grid(row=0, column=1, sticky="w", padx=4, pady=4)
        ttk.Label(grid, text="6-digit PIN").grid(row=1, column=0, sticky="w", padx=4, pady=4)
        ttk.Entry(grid, textvariable=self.pin_var, width=12, show="*").grid(row=1, column=1, sticky="w", padx=4, pady=4)
        ttk.Label(grid, text="(shown on the 3DS login screen)").grid(row=1, column=2, sticky="w")
        ttk.Label(grid, text="Hint: open YTM-3DS on the 3DS and read the PIN + IP there.",
                  style="Muted.TLabel").grid(row=0, column=2, sticky="w", padx=4)

        ttk.Checkbutton(
            grid, text="Send Proxy URL + token",
            variable=self.include_proxy_var,
        ).grid(row=2, column=1, sticky="w", padx=4, pady=3)
        ttk.Checkbutton(
            grid, text="Send YouTube cookies",
            variable=self.include_cookies_var,
        ).grid(row=3, column=0, sticky="w", padx=4, pady=3)
        ttk.Label(grid, text="Cookie source").grid(row=4, column=0, sticky="w", padx=4, pady=3)
        combo = ttk.Combobox(
            grid, textvariable=self.cookie_source_var, values=COOKIE_SOURCES,
            state="readonly", width=16,
        )
        combo.grid(row=4, column=1, sticky="w", padx=4, pady=3)
        combo.bind("<<ComboboxSelected>>", lambda _e: self._sync_cookie_file_state())

        ttk.Label(grid, text="cookies.txt").grid(row=5, column=0, sticky="w", padx=4, pady=3)
        self._cookies_file_entry = ttk.Entry(grid, textvariable=self.cookies_file_var, width=48)
        self._cookies_file_entry.grid(row=5, column=1, sticky="w", padx=4, pady=3)
        self._cookies_browse_btn = ttk.Button(grid, text="Browse…", command=self._browse_cookies)
        self._cookies_browse_btn.grid(row=5, column=2, sticky="w", padx=4, pady=3)

        actions = ttk.Frame(tab)
        actions.pack(fill="x", pady=SIZES["pad_small"])
        ttk.Button(
            actions, text="Connect 3DS", style="Accent.TButton",
            command=self._connect_3ds,
        ).pack(side="left")
        ttk.Label(actions, textvariable=self.connect_status_var, wraplength=640).pack(
            side="left", padx=10, anchor="w"
        )
        ttk.Label(
            tab,
            text="Sends POST http://<3DS-IP>:8080/login (pin, proxy_url, proxy_token, "
                 "cookies). Only youtube.com / music.youtube.com auth cookies are sent.",
            style="Muted.TLabel", wraplength=760,
        ).pack(anchor="w")
        self._sync_cookie_file_state()

    def _sync_cookie_file_state(self) -> None:
        enabled = self.cookie_source_var.get() == "cookies.txt"
        state = "normal" if enabled else "disabled"
        self._cookies_file_entry.configure(state=state)
        self._cookies_browse_btn.configure(state=state)

    # -- Tab 3: SD Sync & Player ------------------------------------------

    def _build_sync_tab(self, tab: ttk.Frame) -> None:
        row = ttk.Frame(tab)
        row.pack(fill="x", pady=(0, SIZES["pad_small"]))
        ttk.Label(row, text="YouTube Music URL").pack(side="left")
        ttk.Entry(row, textvariable=self.url_var).pack(side="left", fill="x", expand=True, padx=8)
        ttk.Button(
            row, text=" Download", style="Accent.TButton",
            image=self._icons.get("download", ""), compound="left",
            command=self._start_download,
        ).pack(side="left")

        folder_row = ttk.Frame(tab)
        folder_row.pack(fill="x", pady=(0, SIZES["pad_small"]))
        ttk.Label(folder_row, text="Save to folder").pack(side="left")
        ttk.Entry(folder_row, textvariable=self.folder_var).pack(
            side="left", fill="x", expand=True, padx=8
        )
        ttk.Button(folder_row, text="Browse…", command=self._browse_folder).pack(side="left")
        ttk.Button(folder_row, text="Refresh tracks", command=self._refresh_tracks).pack(side="left", padx=6)
        ttk.Label(tab, textvariable=self.sync_status_var, wraplength=760).pack(anchor="w")

        self._track_list = tk.Listbox(
            tab, height=SIZES["track_list_height"],
            bg=COLORS["panel_bg"], fg=COLORS["fg"],
            selectbackground=COLORS["accent"], selectforeground="#FFFFFF",
            relief="solid", borderwidth=1, activestyle="none",
        )
        self._track_list.pack(fill="x", pady=(SIZES["pad_small"], SIZES["pad_small"]))
        self._track_list.bind("<Double-Button-1>", lambda _e: self._play_selected())

        controls = ttk.Frame(tab)
        controls.pack(fill="x", pady=(0, SIZES["pad_small"]))
        self._play_btn = ttk.Button(
            controls, text=" Play", width=11,
            image=self._icons.get("play", ""), compound="left",
            command=self._toggle_play,
        )
        self._play_btn.pack(side="left")
        ttk.Button(
            controls, text=" Stop", width=11,
            image=self._icons.get("stop", ""), compound="left",
            command=self._stop_player,
        ).pack(side="left", padx=6)
        ttk.Label(controls, text="Seek").pack(side="left", padx=(10, 4))
        seek = ttk.Scale(controls, from_=0, to=1000, variable=self.seek_var,
                         command=self._on_seek)
        seek.pack(side="left", fill="x", expand=True)
        ttk.Label(controls, textvariable=self.time_var).pack(side="left", padx=8)
        ttk.Label(controls, text="Volume").pack(side="left")
        ttk.Scale(controls, from_=0, to=100, length=110,
                  variable=self.volume_var,
                  command=lambda _v: self.player.set_volume(self.volume_var.get() / 100.0)).pack(side="left", padx=6)
        ttk.Label(tab, textvariable=self.player_status_var, style="Muted.TLabel",
                  wraplength=760).pack(anchor="w")

    # ------------------------------------------------------------------
    # Tab 1 actions
    # ------------------------------------------------------------------

    def _append_log(self, message: str) -> None:
        self._log_text.configure(state="normal")
        self._log_text.insert("end", message + "\n")
        self._log_text.see("end")
        self._log_text.configure(state="disabled")

    def _redetect_lan(self) -> None:
        self._lan_ip = detect_lan_ip()
        self.lan_var.set(self._lan_ip)
        self._update_proxy_url()

    def _update_proxy_url(self) -> None:
        port = self.port_var.get().strip() or str(self.config.port)
        self.proxy_url_var.set(f"http://{self.lan_var.get().strip()}:{port}")

    def _toggle_proxy(self) -> None:
        if self.proxy.is_running:
            self.proxy.stop()
            self.proxy_status_var.set("stopped")
            self._proxy_toggle_btn.configure(text="Start Proxy")
            self._refresh_cache_size()
            return
        try:
            port = int(self.port_var.get())
            if not (1 <= port <= 65535):
                raise ValueError
        except ValueError:
            messagebox.showwarning("YTM-3DS Companion", "Port must be 1–65535.")
            return
        self.config.port = port
        self.config.proxy_token = self.token_var.get().strip() or self.proxy.token
        self.proxy.port = port
        self.proxy.token = self.config.proxy_token
        self.config.save()
        try:
            self.proxy.start()
        except OSError as exc:
            messagebox.showerror("YTM-3DS Companion", f"Could not start proxy: {exc}")
            return
        self._update_proxy_url()
        self.proxy_status_var.set(f"running on {self.proxy_url_var.get()}")
        self._proxy_toggle_btn.configure(text="Stop Proxy")

    def _regenerate_token(self) -> None:
        token = self.config.regenerate_token()
        self.token_var.set(token)
        self.proxy.token = token
        self.config.save()
        self._append_log("proxy token regenerated (reconnect the 3DS to use it)")

    def _refresh_cache_size(self) -> None:
        self.cache_size_var.set(_format_bytes(self.proxy.cache_size_bytes()))

    def _clear_cache(self) -> None:
        freed = self.proxy.clear_cache()
        self._refresh_cache_size()
        self._append_log(f"cache cleared ({_format_bytes(freed)} freed)")

    def _refresh_ytdlp_version(self) -> None:
        def work() -> None:
            self._events.put(("ytdlp_version", get_yt_dlp_version()))

        threading.Thread(target=work, daemon=True).start()

    def _update_ytdlp(self) -> None:
        self.ytdlp_version_var.set("updating…")

        def work() -> None:
            result = update_yt_dlp()
            self._events.put(("ytdlp_version", get_yt_dlp_version()))
            self._events.put(("proxy_log", f"yt-dlp update: {result}"))

        threading.Thread(target=work, daemon=True).start()

    # ------------------------------------------------------------------
    # Tab 2 actions
    # ------------------------------------------------------------------

    def _browse_cookies(self) -> None:
        chosen = filedialog.askopenfilename(
            title="Choose cookies.txt",
            filetypes=[("Netscape cookies", "cookies.txt *.txt"), ("All files", "*.*")],
        )
        if chosen:
            self.cookies_file_var.set(chosen)

    def _connect_3ds(self) -> None:
        ip = self.ip_var.get().strip()
        pin = self.pin_var.get().strip()
        include_proxy = self.include_proxy_var.get()
        include_cookies = self.include_cookies_var.get()
        source = self.cookie_source_var.get()
        cookies_path = Path(self.cookies_file_var.get()) if self.cookies_file_var.get() else None

        # Persist handy fields for next launch.
        self.config.last_3ds_ip = ip
        self.config.cookie_source = source
        self.config.include_proxy = include_proxy
        self.config.include_cookies = include_cookies
        self.config.save()

        self.connect_status_var.set("connecting…")

        def work() -> None:
            try:
                cookie_header = ""
                if include_cookies:
                    cookie_header = extract_cookie_header(source, cookies_path)
                proxy_url = self.proxy_url_var.get()
                result = send_connect(
                    ip, pin, proxy_url=proxy_url,
                    proxy_token=self.token_var.get().strip(),
                    cookies=cookie_header,
                    include_proxy=include_proxy,
                    include_cookies=include_cookies,
                )
                self._events.put(("connect_done", result))
            except Exception as exc:  # user-clean errors from cookie layer
                self._events.put(("connect_error", str(exc)))

        threading.Thread(target=work, daemon=True).start()

    # ------------------------------------------------------------------
    # Tab 3 actions
    # ------------------------------------------------------------------

    def _browse_folder(self) -> None:
        chosen = filedialog.askdirectory(title="Choose download folder")
        if chosen:
            self.folder_var.set(chosen)

    def _start_download(self) -> None:
        url = self.url_var.get().strip()
        folder = Path(self.folder_var.get().strip())
        if not url:
            self.sync_status_var.set("Paste a YouTube Music song or playlist URL first.")
            return
        self.config.download_folder = str(folder)
        self.config.save()
        self.sync_status_var.set("downloading…")

        def work() -> None:
            try:
                paths = download_tracks(
                    url, folder,
                    log=lambda msg: self._events.put(("sync_log", msg)),
                )
                self._events.put(("download_done", paths))
            except Exception as exc:
                self._events.put(("download_error", str(exc)))

        threading.Thread(target=work, daemon=True).start()

    def _refresh_tracks(self) -> None:
        folder = Path(self.folder_var.get().strip() or self.config.config_dir / "downloads")
        tracks = list_audio_files(folder)
        # Keep selection stable-ish: remember current path if still present.
        current = self.player.current
        self.player.set_tracks(tracks)
        if current in tracks:
            self.player.index = tracks.index(current)
        self._track_list.delete(0, "end")
        for path in tracks:
            self._track_list.insert("end", path.name)
        if 0 <= self.player.index < len(tracks):
            self._track_list.selection_set(self.player.index)

    def _play_selected(self) -> None:
        selection = self._track_list.curselection()
        if not selection:
            return
        self._play_index(selection[0])

    def _set_play_btn(self, playing: bool) -> None:
        self._play_btn.configure(
            text=" Pause" if playing else " Play",
            image=self._icons.get("pause" if playing else "play", ""),
        )

    def _play_index(self, index: int) -> None:
        try:
            self.player.play(index)
            self._set_play_btn(True)
            self.player_status_var.set(f"playing: {self.player.current}")
        except PlayerUnavailableError as exc:
            self.player_status_var.set(str(exc))
        except Exception as exc:
            self.player_status_var.set(f"playback failed: {exc}")

    def _toggle_play(self) -> None:
        if self.player.is_playing:
            self.player.pause()
            self._set_play_btn(False)
            return
        if self.player.current is not None and self.player.position() > 0:
            try:
                self.player.play()
                self._set_play_btn(True)
            except PlayerUnavailableError as exc:
                self.player_status_var.set(str(exc))
            return
        selection = self._track_list.curselection()
        if selection:
            self._play_index(selection[0])
        elif self.player.tracks:
            self._play_index(0)

    def _stop_player(self) -> None:
        self.player.stop()
        self._set_play_btn(False)
        self.seek_var.set(0.0)
        self.time_var.set("0:00 / –:––")

    def _on_seek(self, _value: str) -> None:
        duration = self.player.duration()
        if duration and self.player.current:
            try:
                self.player.seek(self.seek_var.get() / 1000.0 * duration)
            except PlayerUnavailableError:
                pass

    # ------------------------------------------------------------------
    # Background event / player polling
    # ------------------------------------------------------------------

    def _poll_events(self) -> None:
        try:
            while True:
                kind, payload = self._events.get_nowait()
                if kind == "proxy_log":
                    self._append_log(str(payload))
                    self._refresh_cache_size()
                elif kind == "ytdlp_version":
                    self.ytdlp_version_var.set(str(payload))
                elif kind == "connect_done":
                    result = payload
                    if result.ok:
                        self.connect_status_var.set(f"Connected to 3DS ({result.message})")
                    else:
                        self.connect_status_var.set(f"Connect failed: {result.message}")
                elif kind == "connect_error":
                    self.connect_status_var.set(f"Connect failed: {payload}")
                elif kind == "sync_log":
                    self.sync_status_var.set(str(payload))
                elif kind == "download_done":
                    names = ", ".join(p.name for p in payload)
                    self.sync_status_var.set(f"downloaded: {names}")
                    self._refresh_tracks()
                elif kind == "download_error":
                    self.sync_status_var.set(f"download failed: {payload}")
        except queue.Empty:
            pass
        self.after(120, self._poll_events)

    def _poll_player(self) -> None:
        if self.player.is_playing or self.player.position() > 0:
            duration = self.player.duration()
            position = self.player.position()
            if duration:
                self.seek_var.set(min(1000.0, position / duration * 1000.0))
                self.time_var.set(f"{_format_time(position)} / {_format_time(duration)}")
            else:
                self.time_var.set(f"{_format_time(position)} / –:––")
        self.after(250, self._poll_player)

    # ------------------------------------------------------------------

    def _on_close(self) -> None:
        try:
            self.player.stop()
        except Exception:
            pass
        if self.proxy.is_running:
            self.proxy.stop()
        try:
            self.config.save()
        except OSError:
            pass
        self.destroy()


def main() -> None:
    config = load_config()
    config.cache_dir.mkdir(parents=True, exist_ok=True)
    app = CompanionApp(config)
    app.mainloop()


if __name__ == "__main__":
    main()

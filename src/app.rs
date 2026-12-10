//! App shell: three `egui` tabs with Win Vista (Frutiger Aero) + Metro themes.
//!
//! Tabs: **Stream Proxy**, **Connect 3DS**, **SD Sync & Player**.
//! All I/O (yt-dlp, HTTP to the 3DS, SD directory scans) runs on background
//! worker threads communicating over an `mpsc` channel so the UI never freezes.

use std::collections::VecDeque;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::mpsc::{sync_channel, Receiver, SyncSender};
use std::sync::Arc;
use std::thread::JoinHandle;

use eframe::egui;

use crate::config::{load_config, AppConfig, COOKIE_SOURCES};
use crate::connect3ds::send_connect;
use crate::cookies::extract_cookie_header;
use crate::downloader::download_tracks;
use crate::network::detect_lan_ip;
use crate::player::{list_audio_files, PreviewPlayer};
use crate::proxy::{get_yt_dlp_version, update_yt_dlp, StreamProxy};
use crate::theme::{self, ThemePalette};

const MAX_LOG_LINES: usize = 200;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Tab {
    Proxy,
    Connect,
    Player,
}

enum WorkerMsg {
    /// Transient progress line (informational; never decides final state).
    Status(String),
    ProxyLog(String),
    YtDlpVersion { gen: u64, version: String },
    Tracks { gen: u64, tracks: Vec<PathBuf> },
    ConnectResult { gen: u64, ok: bool, message: String },
    DownloadDone { gen: u64, ok: bool, message: String },
    LanIp(String),
    LanFailed { message: String },
    CacheSize(u64),
    CacheCleared { freed: u64 },
    CacheFailed { message: String },
    ScanFailed { gen: u64, message: String },
}

pub struct CompanionApp {
    config: AppConfig,
    proxy: StreamProxy,
    tab: Tab,
    status: String,
    status_is_error: bool,
    lan_ip: String,
    port_input: String,
    show_token: bool,
    proxy_logs: VecDeque<String>,
    pin: String,
    cookies_txt_path: String,
    connect_status: String,
    connect_ok: Option<bool>,
    download_url: String,
    tracks: Vec<PathBuf>,
    track_names: Vec<String>,
    selected_track: usize,
    selected_path: Option<PathBuf>,
    three_ds_ip_draft: String,
    visuals_theme: String,
    player: PreviewPlayer,
    volume: f32,
    tx: SyncSender<WorkerMsg>,
    rx: Receiver<WorkerMsg>,
    ytdlp_version: String,
    cache_size: Option<u64>,
    // Single-flight worker state (busy flags + generation ids).
    workers: Vec<JoinHandle<()>>,
    cancel: Arc<AtomicBool>,
    dropped_counter: Arc<AtomicUsize>,
    gen_counter: u64,
    connect_gen: u64,
    download_gen: u64,
    scan_gen: u64,
    ytdlp_gen: u64,
    busy_connect: bool,
    busy_download: bool,
    busy_scan: bool,
    busy_ytdlp: bool,
    busy_cache: bool,
    busy_lan: bool,
}

impl CompanionApp {
    pub fn new(cc: &eframe::CreationContext<'_>) -> Self {
        egui_extras::install_image_loaders(&cc.egui_ctx);

        let config = load_config(None);
        let (tx, rx) = sync_channel::<WorkerMsg>(1024);
        let cache_dir = config.cache_dir();

        let dropped_counter = Arc::new(AtomicUsize::new(0));
        let log_tx = tx.clone();
        let dropped_cb = dropped_counter.clone();
        let proxy_log_cb: Arc<dyn Fn(&str) + Send + Sync> = Arc::new(move |line: &str| {
            // Never block the proxy thread on a full queue: drop + count.
            if log_tx.try_send(WorkerMsg::ProxyLog(line.to_string())).is_err() {
                dropped_cb.fetch_add(1, Ordering::SeqCst);
            }
        });

        let port_input = config.port.to_string();
        let proxy = StreamProxy::new(
            "0.0.0.0",
            config.port,
            &config.proxy_token.clone(),
            cache_dir,
            Some(proxy_log_cb),
            None,
        );
        // Placeholder until async detection returns (never block first frame).
        let lan_ip = if crate::network::is_private_lan_ipv4(&config.lan_ip) {
            config.lan_ip.clone()
        } else {
            "127.0.0.1".to_string()
        };

        let three_ds_ip_draft = config.last_3ds_ip.clone();
        let mut app = Self {
            download_url: String::new(),
            tracks: Vec::new(),
            track_names: Vec::new(),
            selected_track: 0,
            selected_path: None,
            three_ds_ip_draft,
            visuals_theme: String::new(),
            player: PreviewPlayer::new(),
            volume: 0.8,
            config,
            proxy,
            tab: Tab::Proxy,
            status: "Ready.".into(),
            status_is_error: false,
            lan_ip,
            port_input,
            show_token: false,
            proxy_logs: VecDeque::new(),
            pin: String::new(),
            cookies_txt_path: String::new(),
            connect_status: String::new(),
            connect_ok: None,
            tx,
            rx,
            ytdlp_version: "checking...".into(),
            cache_size: None,
            workers: Vec::new(),
            cancel: Arc::new(AtomicBool::new(false)),
            dropped_counter,
            gen_counter: 0,
            connect_gen: 0,
            download_gen: 0,
            scan_gen: 0,
            ytdlp_gen: 0,
            busy_connect: false,
            busy_download: false,
            busy_scan: false,
            busy_ytdlp: false,
            busy_cache: false,
            busy_lan: false,
        };

        app.spawn_ytdlp_version_check();
        app.spawn_refresh_tracks();
        app.spawn_lan_detect();
        app.spawn_cache_size();
        app
    }

    fn proxy_url(&self) -> String {
        self.proxy.proxy_url(&self.lan_ip)
    }

    /// Persist config; on failure surface a visible error status.
    /// Returns true only when the save succeeded.
    fn save_config(&mut self) -> bool {
        self.config.port = self.proxy.port;
        match self.config.save() {
            Ok(_) => true,
            Err(e) => {
                self.status_is_error = true;
                self.status = format!("Could not save settings: {e}");
                false
            }
        }
    }

    fn next_gen(&mut self) -> u64 {
        self.gen_counter += 1;
        self.gen_counter
    }

    fn track_worker(&mut self, handle: JoinHandle<()>) {
        self.workers.push(handle);
    }

    fn push_log(&mut self, line: String) {
        if self.proxy_logs.len() >= MAX_LOG_LINES {
            self.proxy_logs.pop_front();
        }
        self.proxy_logs.push_back(line);
    }

    fn spawn_ytdlp_version_check(&mut self) {
        if self.busy_ytdlp {
            return;
        }
        let gen = self.next_gen();
        self.ytdlp_gen = gen;
        self.busy_ytdlp = true;
        let tx = self.tx.clone();
        let handle = std::thread::spawn(move || {
            let version = catch_unwind(AssertUnwindSafe(get_yt_dlp_version))
                .unwrap_or_else(|_| "unknown (worker error)".to_string());
            let _ = tx.send(WorkerMsg::YtDlpVersion { gen, version });
        });
        self.track_worker(handle);
    }

    fn spawn_refresh_tracks(&mut self) {
        if self.busy_scan {
            return;
        }
        let folder_str = self.config.download_folder.trim().to_string();
        if folder_str.is_empty() {
            return;
        }
        let gen = self.next_gen();
        self.scan_gen = gen;
        self.busy_scan = true;
        let tx = self.tx.clone();
        let handle = std::thread::spawn(move || {
            match catch_unwind(AssertUnwindSafe(|| {
                list_audio_files(&PathBuf::from(folder_str))
            })) {
                Ok(tracks) => {
                    let _ = tx.send(WorkerMsg::Tracks { gen, tracks });
                }
                Err(_) => {
                    let _ = tx.send(WorkerMsg::ScanFailed {
                        gen,
                        message: "Track scan failed unexpectedly; keeping previous list."
                            .into(),
                    });
                }
            }
        });
        self.track_worker(handle);
    }

    fn spawn_lan_detect(&mut self) {
        if self.busy_lan {
            return;
        }
        self.busy_lan = true;
        let tx = self.tx.clone();
        let handle = std::thread::spawn(move || {
            match catch_unwind(AssertUnwindSafe(detect_lan_ip)) {
                Ok(ip) => {
                    let _ = tx.send(WorkerMsg::LanIp(ip));
                }
                Err(_) => {
                    let _ = tx.send(WorkerMsg::LanFailed {
                        message: "LAN detection failed; keeping previous address.".into(),
                    });
                }
            }
        });
        self.track_worker(handle);
    }

    fn spawn_cache_size(&mut self) {
        if self.busy_cache {
            return;
        }
        self.busy_cache = true;
        let tx = self.tx.clone();
        let extractor = self.proxy.extractor.clone();
        let handle = std::thread::spawn(move || {
            match catch_unwind(AssertUnwindSafe(|| extractor.cache_size_bytes())) {
                Ok(size) => {
                    let _ = tx.send(WorkerMsg::CacheSize(size));
                }
                Err(_) => {
                    let _ = tx.send(WorkerMsg::CacheFailed {
                        message: "Cache size check failed.".into(),
                    });
                }
            }
        });
        self.track_worker(handle);
    }

    fn spawn_clear_cache(&mut self) {
        if self.busy_cache {
            return;
        }
        self.busy_cache = true;
        let tx = self.tx.clone();
        let extractor = self.proxy.extractor.clone();
        let handle = std::thread::spawn(move || {
            match catch_unwind(AssertUnwindSafe(|| extractor.clear_cache())) {
                Ok(freed) => {
                    let _ = tx.send(WorkerMsg::CacheCleared { freed });
                    let _ = tx.send(WorkerMsg::CacheSize(0));
                }
                Err(_) => {
                    let _ = tx.send(WorkerMsg::CacheFailed {
                        message: "Cache clear failed unexpectedly.".into(),
                    });
                }
            }
        });
        self.track_worker(handle);
    }

    fn spawn_connect(&mut self) {
        if self.busy_connect {
            return;
        }
        let gen = self.next_gen();
        self.connect_gen = gen;
        self.busy_connect = true;
        let tx = self.tx.clone();
        let ip = self.config.last_3ds_ip.clone();
        let pin = self.pin.clone();
        let proxy_url = self.proxy_url();
        let token = self.config.proxy_token.clone();
        let include_proxy = self.config.include_proxy;
        let include_cookies = self.config.include_cookies;
        let source = self.config.cookie_source.clone();
        let cookies_path = self.cookies_txt_path.clone();
        let handle = std::thread::spawn(move || {
            let work = AssertUnwindSafe(move || {
                let mut cookies = String::new();
                if include_cookies {
                    let path = if cookies_path.trim().is_empty() {
                        None
                    } else {
                        Some(PathBuf::from(cookies_path.trim()))
                    };
                    match extract_cookie_header(&source, path.as_deref()) {
                        Ok(h) => cookies = h,
                        Err(e) => {
                            return (false, format!("Cookie extraction failed: {e}"));
                        }
                    }
                }
                let result = send_connect(
                    &ip,
                    &pin,
                    &proxy_url,
                    &token,
                    &cookies,
                    include_proxy,
                    include_cookies,
                );
                (result.ok, result.message)
            });
            match catch_unwind(work) {
                Ok((ok, message)) => {
                    let _ = tx.send(WorkerMsg::ConnectResult { gen, ok, message });
                }
                Err(_) => {
                    let _ = tx.send(WorkerMsg::ConnectResult {
                        gen,
                        ok: false,
                        message: "connect worker failed unexpectedly".into(),
                    });
                }
            }
        });
        self.track_worker(handle);
    }

    fn spawn_download(&mut self) {
        if self.busy_download {
            return;
        }
        let gen = self.next_gen();
        self.download_gen = gen;
        self.busy_download = true;
        let tx = self.tx.clone();
        let url = self.download_url.clone();
        let folder = PathBuf::from(self.config.download_folder.trim());
        let cancel = self.cancel.clone();
        let dropped = self.dropped_counter.clone();
        let handle = std::thread::spawn(move || {
            let tx_log = tx.clone();
            let dropped_log = dropped.clone();
            let log = move |line: &str| {
                // Progress lines are droppable; terminal results use send().
                if tx_log
                    .try_send(WorkerMsg::Status(line.to_string()))
                    .is_err()
                {
                    dropped_log.fetch_add(1, Ordering::SeqCst);
                }
            };
            let work = AssertUnwindSafe(|| download_tracks(&url, &folder, &log, &cancel));
            match catch_unwind(work) {
                Ok(Ok(paths)) => {
                    let _ = tx.send(WorkerMsg::DownloadDone {
                        gen,
                        ok: true,
                        message: format!(
                            "Downloaded {} track(s) to {}",
                            paths.len(),
                            folder.display()
                        ),
                    });
                    match catch_unwind(AssertUnwindSafe(|| list_audio_files(&folder))) {
                        Ok(tracks) => {
                            let _ = tx.send(WorkerMsg::Tracks { gen, tracks });
                        }
                        Err(_) => {
                            let _ = tx.send(WorkerMsg::ScanFailed {
                                gen,
                                message:
                                    "Track list refresh failed after download.".into(),
                            });
                        }
                    }
                }
                Ok(Err(e)) => {
                    let _ = tx.send(WorkerMsg::DownloadDone {
                        gen,
                        ok: false,
                        message: format!("Download failed: {e}"),
                    });
                }
                Err(_) => {
                    let _ = tx.send(WorkerMsg::DownloadDone {
                        gen,
                        ok: false,
                        message: "Download failed: worker crashed".into(),
                    });
                }
            }
        });
        self.track_worker(handle);
    }

    fn spawn_ytdlp_update(&mut self) {
        if self.busy_ytdlp {
            return;
        }
        let gen = self.next_gen();
        self.ytdlp_gen = gen;
        self.busy_ytdlp = true;
        let tx = self.tx.clone();
        let cancel = self.cancel.clone();
        let handle = std::thread::spawn(move || {
            let msg = catch_unwind(AssertUnwindSafe(|| update_yt_dlp(Some(&cancel))))
                .unwrap_or_else(|_| "yt-dlp update worker failed".to_string());
            let ver = catch_unwind(AssertUnwindSafe(get_yt_dlp_version))
                .unwrap_or_else(|_| "unknown (worker error)".to_string());
            let _ = tx.send(WorkerMsg::ProxyLog(format!("yt-dlp update: {msg}")));
            let _ = tx.send(WorkerMsg::YtDlpVersion { gen, version: ver });
            let _ = tx.send(WorkerMsg::Status(format!("yt-dlp update: {msg}")));
        });
        self.track_worker(handle);
    }

    fn drain_worker(&mut self) {
        // Surface dropped proxy-log count once per frame.
        let dropped = self.dropped_counter.swap(0, Ordering::SeqCst);
        if dropped > 0 {
            self.push_log(format!("({dropped} subsequent log lines dropped)"));
        }
        // Reap finished workers so the handle list stays small.
        self.workers.retain(|h| !h.is_finished());
        // Cap per-frame work so a flooded queue cannot freeze the UI.
        for _ in 0..256 {
            let Ok(msg) = self.rx.try_recv() else { break };
            match msg {
                WorkerMsg::Status(s) => {
                    // Progress/info only; terminal outcomes set the flag.
                    if !self.status_is_error {
                        self.status = s;
                    }
                }
                WorkerMsg::ProxyLog(line) => self.push_log(line),
                WorkerMsg::YtDlpVersion { gen, version } => {
                    if gen == self.ytdlp_gen {
                        self.ytdlp_version = version;
                        self.busy_ytdlp = false;
                    }
                }
                WorkerMsg::Tracks { gen, tracks } => {
                    // Accept by generation only: DownloadDone (sent first)
                    // already cleared busy_download when Tracks arrives.
                    let is_scan = gen == self.scan_gen;
                    let is_download = gen == self.download_gen;
                    if !is_scan && !is_download {
                        continue; // stale scan/download result
                    }
                    if is_scan {
                        self.busy_scan = false;
                    }
                    let was_playing = self.player.current().map(|p| p.to_path_buf());
                    let prev_selected = self.selected_path.clone();
                    self.tracks = tracks;
                    self.track_names = self
                        .tracks
                        .iter()
                        .map(|p| {
                            p.file_name()
                                .map(|n| n.to_string_lossy().to_string())
                                .unwrap_or_default()
                        })
                        .collect();
                    if let Some(prev) = &prev_selected {
                        if let Some(i) = self.tracks.iter().position(|p| p == prev) {
                            self.selected_track = i;
                        }
                    }
                    if self.selected_track >= self.tracks.len() {
                        self.selected_track = 0;
                    }
                    self.selected_path = self.tracks.get(self.selected_track).cloned();
                    self.player
                        .set_tracks(self.tracks.clone(), self.selected_track);
                    if let Some(playing) = was_playing {
                        if !self.tracks.contains(&playing) {
                            self.status_is_error = true;
                            self.status =
                                "Playing track was removed from the folder; playback stopped."
                                    .into();
                        }
                    }
                }
                WorkerMsg::ConnectResult { gen, ok, message } => {
                    if gen != self.connect_gen {
                        continue;
                    }
                    self.busy_connect = false;
                    self.connect_ok = Some(ok);
                    self.connect_status = message.clone();
                    self.status_is_error = !ok;
                    self.status = if ok {
                        format!("Connected to 3DS: {message}")
                    } else {
                        format!("Connect failed: {message}")
                    };
                }
                WorkerMsg::DownloadDone { gen, ok, message } => {
                    if gen != self.download_gen {
                        continue;
                    }
                    self.busy_download = false;
                    self.status_is_error = !ok;
                    self.status = message;
                    if ok {
                        self.spawn_cache_size();
                    }
                }
                WorkerMsg::LanIp(ip) => {
                    self.busy_lan = false;
                    self.lan_ip = ip.clone();
                    self.config.lan_ip = ip;
                    self.save_config();
                }
                WorkerMsg::LanFailed { message } => {
                    self.busy_lan = false;
                    self.status_is_error = true;
                    self.status = message;
                }
                WorkerMsg::CacheFailed { message } => {
                    self.busy_cache = false;
                    self.status_is_error = true;
                    self.status = message;
                }
                WorkerMsg::ScanFailed { gen, message } => {
                    if gen == self.scan_gen {
                        self.busy_scan = false;
                    }
                    if gen == self.download_gen {
                        self.busy_download = false;
                    }
                    self.status_is_error = true;
                    self.status = message;
                }
                WorkerMsg::CacheSize(size) => {
                    self.cache_size = Some(size);
                    self.busy_cache = false;
                }
                WorkerMsg::CacheCleared { freed } => {
                    let msg = format!("Cache cleared ({freed} bytes freed).");
                    self.push_log(msg.clone());
                    self.status_is_error = false;
                    self.status = msg;
                }
            }
        }
    }

    fn toggle_theme(&mut self) {
        let previous = self.config.ui_theme.clone();
        self.config.ui_theme = if self.config.ui_theme == "win_vista" {
            "metro".to_string()
        } else {
            "win_vista".to_string()
        };
        if !self.save_config() {
            self.config.ui_theme = previous;
        }
    }

    fn apply_port_input(&mut self) -> bool {
        match self.port_input.trim().parse::<u16>() {
            Ok(p) if p > 0 => {
                if self.proxy.is_running() && p != self.proxy.bound_port() {
                    self.status_is_error = true;
                    self.status =
                        "Proxy is running: stop it before changing the port.".into();
                    self.port_input = self.proxy.bound_port().to_string();
                    return false;
                }
                let previous = self.config.port;
                self.proxy.port = p;
                self.config.port = p;
                if self.save_config() {
                    true
                } else {
                    self.proxy.port = previous;
                    self.config.port = previous;
                    self.port_input = previous.to_string();
                    false
                }
            }
            _ => {
                self.status_is_error = true;
                self.status = "Port must be a number between 1 and 65535.".into();
                self.port_input = self.proxy.port.to_string();
                false
            }
        }
    }
}

impl eframe::App for CompanionApp {
    fn update(&mut self, ctx: &egui::Context, _frame: &mut eframe::Frame) {
        self.drain_worker();
        self.player.poll();
        // Reapply the full style only when the theme actually changed.
        let p = if self.visuals_theme != self.config.ui_theme {
            self.visuals_theme = self.config.ui_theme.clone();
            theme::apply_visuals(ctx, &self.config.ui_theme)
        } else {
            theme::palette_for(&self.config.ui_theme)
        };

        // Top Aurora / Metro header banner
        egui::TopBottomPanel::top("header_banner")
            .frame(egui::Frame::none())
            .show(ctx, |ui| {
                if theme::show_header_banner(ui, p) {
                    self.toggle_theme();
                }
            });

        // Navigation tab bar with glossy Frutiger Aero icons
        egui::TopBottomPanel::top("nav_tabs")
            .frame(
                egui::Frame::none()
                    .fill(p.panel_background)
                    .inner_margin(egui::Margin::symmetric(12.0, 8.0)),
            )
            .show(ctx, |ui| {
                ui.horizontal(|ui| {
                    self.tab_button(ui, p, Tab::Proxy, "proxy", "Stream Proxy");
                    self.tab_button(ui, p, Tab::Connect, "connect", "Connect 3DS");
                    self.tab_button(ui, p, Tab::Player, "sync", "SD Sync & Player");

                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        ui.label(
                            egui::RichText::new(format!("yt-dlp: {}", self.ytdlp_version))
                                .color(p.muted_text)
                                .small(),
                        );
                    });
                });
            });

        // Bottom status strip
        egui::TopBottomPanel::bottom("status_bar")
            .frame(
                egui::Frame::none()
                    .fill(p.card_background)
                    .stroke(egui::Stroke::new(1.0_f32, p.border))
                    .inner_margin(egui::Margin::symmetric(12.0, 6.0)),
            )
            .show(ctx, |ui| {
                let color = if self.status_is_error {
                    p.error
                } else {
                    p.muted_text
                };
                ui.label(egui::RichText::new(&self.status).color(color).small());
            });

        // Main tab content
        egui::CentralPanel::default()
            .frame(
                egui::Frame::none()
                    .fill(p.panel_background)
                    .inner_margin(egui::Margin::symmetric(12.0, 4.0)),
            )
            .show(ctx, |ui| {
                egui::ScrollArea::vertical()
                    .auto_shrink([false, false])
                    .show(ui, |ui| match self.tab {
                        Tab::Proxy => self.proxy_tab(ui, p),
                        Tab::Connect => self.connect_tab(ui, p),
                        Tab::Player => self.player_tab(ui, p),
                    });
            });

        ctx.request_repaint_after(std::time::Duration::from_millis(200));
    }

    fn on_exit(&mut self, _gl: Option<&eframe::glow::Context>) {
        // Cancel in-flight workers first so subprocesses die promptly,
        // then join them before saving (bounded by worker deadlines).
        self.cancel.store(true, Ordering::SeqCst);
        self.player.stop();
        if self.proxy.is_running() {
            self.proxy.stop();
        }
        // Bounded join: give workers 2s to observe cancel and finish,
        // then detach (process exit terminates any stragglers).
        let pending: Vec<JoinHandle<()>> = std::mem::take(&mut self.workers);
        if !pending.is_empty() {
            let (tx, rx) = std::sync::mpsc::channel::<()>();
            std::thread::spawn(move || {
                for handle in pending {
                    let _ = handle.join();
                }
                let _ = tx.send(());
            });
            if rx
                .recv_timeout(std::time::Duration::from_secs(2))
                .is_err()
            {
                eprintln!("warning: worker threads did not stop within 2s; detaching");
            }
        }
        self.save_config();
    }
}

impl CompanionApp {
    fn tab_button(
        &mut self,
        ui: &mut egui::Ui,
        p: &ThemePalette,
        target: Tab,
        icon: &str,
        label: &str,
    ) {
        let active = self.tab == target;
        let fill = if active {
            p.tab_active_bg
        } else {
            p.tab_inactive_bg
        };
        let text_color = if active { p.primary } else { p.text };
        let stroke = if active {
            egui::Stroke::new(1.5_f32, p.primary)
        } else {
            egui::Stroke::new(1.0_f32, p.border)
        };
        let rounding = if p.name == "win_vista" {
            egui::Rounding::same(6.0)
        } else {
            egui::Rounding::same(2.0)
        };
        let icon_img = egui::Image::new(theme::icon_image_for(icon, p.is_dark))
            .fit_to_exact_size(egui::Vec2::splat(18.0));
        let icon_img = if p.is_dark {
            // Dull the glossy Vista icon artwork for Metro.
            icon_img.tint(egui::Color32::from_rgb(200, 200, 200))
        } else {
            icon_img
        };
        let btn = egui::Button::image_and_text(
            icon_img,
            egui::RichText::new(label).color(text_color).strong(),
        )
        .fill(fill)
        .stroke(stroke)
        .rounding(rounding);

        if ui.add(btn).clicked() {
            self.tab = target;
        }
    }

    fn proxy_tab(&mut self, ui: &mut egui::Ui, p: &ThemePalette) {
        theme::card_frame(p).show(ui, |ui| {
            ui.set_width(ui.available_width());
            ui.horizontal(|ui| {
                let running = self.proxy.is_running();
                let status_text = if running {
                    format!("Running on {}", self.proxy_url())
                } else {
                    "Stopped".to_string()
                };
                let status_color = if running { p.success } else { p.muted_text };
                ui.label(egui::RichText::new("Status:").color(p.text).strong());
                ui.label(egui::RichText::new(status_text).color(status_color).strong());

                ui.add_space(10.0);
                if running {
                    if ui.button("Stop Proxy").clicked() {
                        self.proxy.stop();
                        self.status_is_error = false;
                        self.status = format!("Proxy stopped on {}", self.proxy_url());
                    }
                } else if theme::accent_button(ui, p, Some("proxy"), "Start Proxy").clicked()
                    && self.apply_port_input() {
                        match self.proxy.start() {
                            Ok(()) => {
                                self.status_is_error = false;
                                self.status = format!("Proxy listening at {}", self.proxy_url());
                            }
                            Err(e) => {
                                self.status_is_error = true;
                                self.status = format!("Proxy failed to start: {e}");
                            }
                        }
                    }
            });

            ui.add_space(8.0);
            egui::Grid::new("proxy_settings_grid")
                .num_columns(3)
                .spacing([10.0, 8.0])
                .show(ui, |ui| {
                    ui.label("Port");
                    ui.vertical(|ui| {
                        let port_resp = ui.add_sized(
                            [90.0, 24.0],
                            egui::TextEdit::singleline(&mut self.port_input),
                        );
                        if port_resp.lost_focus() {
                            self.apply_port_input();
                        }
                        ui.label(
                            egui::RichText::new("Default 8787 (LAN only)")
                                .color(p.muted_text)
                                .small(),
                        );
                    });
                    ui.label("");
                    ui.end_row();

                    ui.label("LAN IPv4");
                    let lan_resp = ui.add_sized(
                        [180.0, 24.0],
                        egui::TextEdit::singleline(&mut self.lan_ip),
                    );
                    if lan_resp.lost_focus() {
                        if crate::network::is_private_lan_ipv4(&self.lan_ip) {
                            self.config.lan_ip = self.lan_ip.clone();
                            self.status_is_error = false;
                            self.save_config();
                        } else {
                            self.status_is_error = true;
                            self.status =
                                "LAN IPv4 must be a private LAN address.".into();
                            self.lan_ip = if self.config.lan_ip.is_empty() {
                                "127.0.0.1".to_string()
                            } else {
                                self.config.lan_ip.clone()
                            };
                        }
                    }
                    if ui
                        .add_enabled(!self.busy_lan, egui::Button::new("Re-detect"))
                        .clicked()
                    {
                        self.spawn_lan_detect();
                    }
                    ui.end_row();

                    ui.label("Proxy URL");
                    let url_text = self.proxy_url();
                    egui::Frame::none()
                        .fill(p.input_background)
                        .stroke(egui::Stroke::new(1.0_f32, p.border))
                        .rounding(theme::inner_rounding(p))
                        .inner_margin(egui::Margin::same(4.0))
                        .show(ui, |ui| {
                            ui.label(
                                egui::RichText::new(url_text)
                                    .color(p.text)
                                    .monospace(),
                            );
                        });
                    ui.label("");
                    ui.end_row();

                    ui.label("Proxy token");
                    let tok_display = if self.show_token {
                        self.config.proxy_token.clone()
                    } else {
                        "••••••••••••••••••".to_string()
                    };
                    egui::Frame::none()
                        .fill(p.input_background)
                        .stroke(egui::Stroke::new(1.0_f32, p.border))
                        .rounding(theme::inner_rounding(p))
                        .inner_margin(egui::Margin::same(4.0))
                        .show(ui, |ui| {
                            ui.label(
                                egui::RichText::new(tok_display)
                                    .color(p.text)
                                    .monospace(),
                            );
                        });
                    ui.with_layout(
                        egui::Layout::left_to_right(egui::Align::Center),
                        |ui| {
                        let toggle_txt = if self.show_token { "Hide" } else { "Show" };
                        if ui.button(toggle_txt).clicked() {
                            self.show_token = !self.show_token;
                        }
                        if ui.button("Regenerate").clicked() {
                            let previous = self.config.proxy_token.clone();
                            let new_token = self.config.regenerate_token();
                            self.proxy.token = new_token.to_string();
                            if self.save_config() {
                                self.push_log(
                                    "Proxy token regenerated — reconnect the 3DS to apply."
                                        .into(),
                                );
                                self.status_is_error = false;
                                self.status = "New proxy token generated and saved.".into();
                            } else {
                                self.config.proxy_token = previous.clone();
                                self.proxy.token = previous;
                            }
                        }
                    });
                    ui.end_row();
                });

            ui.add_space(8.0);
            ui.horizontal(|ui| {
                match self.cache_size {
                    Some(bytes) => {
                        let mb = bytes as f64 / (1024.0 * 1024.0);
                        ui.label(format!("Cache: {mb:.1} MB"));
                    }
                    None => {
                        ui.label("Cache: ...");
                    }
                }
                if ui
                    .add_enabled(!self.busy_cache, egui::Button::new("Clear Cache"))
                    .clicked()
                {
                    self.spawn_clear_cache();
                    self.status_is_error = false;
                    self.status = "Clearing cache in background...".into();
                }
                ui.separator();
                if ui
                    .add_enabled(!self.busy_ytdlp, egui::Button::new("Update yt-dlp"))
                    .clicked()
                {
                    self.spawn_ytdlp_update();
                    self.status_is_error = false;
                    self.status = "Updating yt-dlp in background...".into();
                }
                if ui
                    .add_enabled(!self.busy_ytdlp, egui::Button::new("Check yt-dlp"))
                    .clicked()
                {
                    self.ytdlp_version = "checking...".into();
                    self.spawn_ytdlp_version_check();
                }
            });
        });

        ui.add_space(10.0);
        theme::card_frame(p).show(ui, |ui| {
            ui.set_width(ui.available_width());
            ui.label(egui::RichText::new("Live Request Log").strong().color(p.primary));
            ui.add_space(4.0);
            egui::Frame::none()
                .fill(p.log_background)
                .stroke(egui::Stroke::new(1.0_f32, p.border))
                .rounding(theme::inner_rounding(p))
                .inner_margin(egui::Margin::same(8.0))
                .show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    egui::ScrollArea::vertical()
                        .id_salt("proxy_log_scroll")
                        .auto_shrink([false, false])
                        .min_scrolled_height(140.0)
                        .max_height(200.0)
                        .stick_to_bottom(true)
                        .show(ui, |ui| {
                            if self.proxy_logs.is_empty() {
                                ui.label(
                                    egui::RichText::new(
                                        "No requests yet. Click Start Proxy and play a track on your 3DS.",
                                    )
                                    .color(p.muted_text)
                                    .monospace(),
                                );
                            } else {
                                for line in &self.proxy_logs {
                                    ui.label(egui::RichText::new(line).monospace().small());
                                }
                            }
                        });
                });
        });
        ui.add_space(12.0);
    }

    fn connect_tab(&mut self, ui: &mut egui::Ui, p: &ThemePalette) {
        theme::card_frame(p).show(ui, |ui| {
            ui.set_width(ui.available_width());
            ui.label(
                egui::RichText::new("1-Click Wi-Fi Setup for YTM-3DS")
                    .strong()
                    .color(p.primary),
            );
            ui.label(
                egui::RichText::new(
                    "Open YTM-3DS on your console → Settings → Wi-Fi Sign-In, then enter the IP and 6-digit PIN below.",
                )
                .color(p.muted_text)
                .small(),
            );
            ui.add_space(10.0);

            egui::Grid::new("connect_grid")
                .num_columns(3)
                .spacing([10.0, 8.0])
                .show(ui, |ui| {
                    ui.label("3DS IP address");
                    ui.vertical(|ui| {
                        if ui
                            .add_sized(
                                [180.0, 24.0],
                                egui::TextEdit::singleline(&mut self.three_ds_ip_draft)
                                    .hint_text("192.168.1.42"),
                            )
                            .lost_focus()
                        {
                            if crate::network::is_valid_ipv4(&self.three_ds_ip_draft) {
                                self.config.last_3ds_ip = self.three_ds_ip_draft.clone();
                                self.status_is_error = false;
                                self.save_config();
                            } else {
                                self.status_is_error = true;
                                self.status = "3DS IP must be a valid IPv4 address.".into();
                                self.three_ds_ip_draft = self.config.last_3ds_ip.clone();
                            }
                        }
                        ui.label(
                            egui::RichText::new("Shown on the 3DS screen")
                                .color(p.muted_text)
                                .small(),
                        );
                    });
                    ui.label("");
                    ui.end_row();

                    ui.label("6-digit PIN");
                    ui.vertical(|ui| {
                        let pin_resp = ui.add_sized(
                            [120.0, 24.0],
                            egui::TextEdit::singleline(&mut self.pin)
                                .password(true)
                                .hint_text("123456"),
                        );
                        if pin_resp.lost_focus()
                            && !self.pin.is_empty()
                            && !crate::connect3ds::is_valid_pin(&self.pin)
                        {
                            self.status_is_error = true;
                            self.status = "PIN must be exactly 6 digits.".into();
                        }
                        ui.label(
                            egui::RichText::new("Single-use PIN on 3DS")
                                .color(p.muted_text)
                                .small(),
                        );
                    });
                    ui.label("");
                    ui.end_row();

                    ui.label("Cookie source");
                    egui::ComboBox::from_id_salt("cookie_source")
                        .selected_text(&self.config.cookie_source)
                        .show_ui(ui, |ui| {
                            for s in COOKIE_SOURCES {
                                if ui
                                    .selectable_value(
                                        &mut self.config.cookie_source,
                                        s.to_string(),
                                        s,
                                    )
                                    .changed()
                                {
                                    self.save_config();
                                }
                            }
                        });
                    ui.label(
                        egui::RichText::new("YouTube-only auth cookies")
                            .color(p.muted_text)
                            .small(),
                    );
                    ui.end_row();

                    if self.config.cookie_source == "cookies.txt" {
                        ui.label("cookies.txt path");
                        ui.add_sized(
                            [300.0, 24.0],
                            egui::TextEdit::singleline(&mut self.cookies_txt_path)
                                .hint_text("C:\\Users\\you\\Desktop\\cookies.txt"),
                        )
                        .on_hover_text(self.cookies_txt_path.clone());
                        ui.label("");
                        ui.end_row();
                    }
                });

            ui.add_space(8.0);
            ui.label("Payload");
            if ui
                .checkbox(&mut self.config.include_proxy, "Send Proxy URL + token")
                .changed()
            {
                self.save_config();
            }
            if ui
                .checkbox(&mut self.config.include_cookies, "Send YouTube cookies")
                .changed()
            {
                self.save_config();
            }

            ui.add_space(12.0);
            ui.horizontal(|ui| {
                if theme::accent_button_enabled(
                    ui,
                    p,
                    Some("connect"),
                    "Connect 3DS",
                    !self.busy_connect,
                )
                .clicked()
                {
                    let draft_ip = self.three_ds_ip_draft.trim().to_string();
                    if !crate::network::is_valid_ipv4(&draft_ip) {
                        self.status_is_error = true;
                        self.status = "Enter a valid 3DS IP address first.".into();
                    } else if !crate::network::is_private_lan_ipv4(&draft_ip) {
                        self.status_is_error = true;
                        self.status =
                            "3DS IP must be a private LAN address (e.g. 192.168.x.x).".into();
                    } else if !crate::connect3ds::is_valid_pin(&self.pin) {
                        self.status_is_error = true;
                        self.status = "PIN must be exactly 6 digits.".into();
                    } else if self.config.cookie_source == "cookies.txt"
                        && self.config.include_cookies
                        && !self.cookies_txt_path.trim().is_empty()
                        && !PathBuf::from(self.cookies_txt_path.trim()).is_file()
                    {
                        self.status_is_error = true;
                        self.status = format!(
                            "cookies.txt not found: {}",
                            self.cookies_txt_path.trim()
                        );
                    } else {
                        self.config.last_3ds_ip = draft_ip;
                        self.status_is_error = false;
                        self.save_config();
                        self.connect_ok = None;
                        self.connect_status = "Connecting to 3DS...".into();
                        self.spawn_connect();
                    }
                }
                if !self.connect_status.is_empty() {
                    let color = match self.connect_ok {
                        Some(true) => p.success,
                        Some(false) => p.error,
                        None => p.muted_text,
                    };
                    ui.label(egui::RichText::new(&self.connect_status).color(color));
                }
            });

            ui.add_space(8.0);
            ui.label(
                egui::RichText::new(
                    "Sends POST http://<3DS-IP>:8080/login on your local Wi-Fi only. Cookies from non-YouTube domains are never read or sent.",
                )
                .color(p.muted_text)
                .small(),
            );
        });
        ui.add_space(12.0);
    }

    fn player_tab(&mut self, ui: &mut egui::Ui, p: &ThemePalette) {
        theme::card_frame(p).show(ui, |ui| {
            ui.set_width(ui.available_width());
            ui.label(
                egui::RichText::new("Offline SD Sync (Playlists & Songs)")
                    .strong()
                    .color(p.primary),
            );
            ui.add_space(6.0);

            egui::Grid::new("sync_grid")
                .num_columns(3)
                .spacing([8.0, 8.0])
                .show(ui, |ui| {
                    ui.label("YouTube Music URL");
                    ui.add_sized(
                        [380.0, 24.0],
                        egui::TextEdit::singleline(&mut self.download_url)
                            .hint_text("https://music.youtube.com/playlist?list=..."),
                    )
                    .on_hover_text(self.download_url.clone());
                    if theme::accent_button_enabled(
                        ui,
                        p,
                        Some("download"),
                        "Download",
                        !self.busy_download,
                    )
                    .clicked()
                    {
                        self.save_config();
                        let folder_path =
                            PathBuf::from(self.config.download_folder.trim());
                        if let Err(e) =
                            crate::downloader::validate_download_url(&self.download_url)
                        {
                            self.status_is_error = true;
                            self.status = format!("Download URL: {e}");
                        } else if self.config.download_folder.trim().is_empty() {
                            self.status_is_error = true;
                            self.status = "Enter a download folder (e.g. D:\\music) first.".into();
                        } else if folder_path.exists() && !folder_path.is_dir() {
                            self.status_is_error = true;
                            self.status =
                                "Download folder path exists but is not a folder.".into();
                        } else {
                            self.spawn_download();
                            self.status_is_error = false;
                            self.status = "Downloading tracks in background...".into();
                        }
                    }
                    ui.end_row();

                    ui.label("Save to folder");
                    let folder_resp = ui.add_enabled_ui(
                        !(self.busy_scan || self.busy_download),
                        |ui| {
                            ui.add_sized(
                                [380.0, 24.0],
                                egui::TextEdit::singleline(
                                    &mut self.config.download_folder,
                                )
                                .hint_text("D:\\music (3DS SD card)"),
                            )
                        },
                    );
                    let folder_resp = folder_resp.inner;
                    let folder_lost_focus = folder_resp.lost_focus();
                    folder_resp.on_hover_text(self.config.download_folder.clone());
                    if folder_lost_focus {
                        self.save_config();
                    }
                    if ui
                        .add_enabled(!self.busy_scan, egui::Button::new("Refresh Tracks"))
                        .clicked()
                    {
                        self.save_config();
                        if self.config.download_folder.trim().is_empty() {
                            self.status_is_error = true;
                            self.status =
                                "Enter a download folder first, then Refresh Tracks.".into();
                        } else {
                            self.spawn_refresh_tracks();
                        }
                    }
                    ui.end_row();
                });
        });

        ui.add_space(10.0);
        theme::card_frame(p).show(ui, |ui| {
            ui.set_width(ui.available_width());
            ui.label(
                egui::RichText::new(format!("Local Tracks ({})", self.tracks.len()))
                    .strong()
                    .color(p.primary),
            );
            ui.add_space(4.0);

            egui::Frame::none()
                .fill(p.log_background)
                .stroke(egui::Stroke::new(1.0_f32, p.border))
                .rounding(theme::inner_rounding(p))
                .inner_margin(egui::Margin::same(6.0))
                .show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    egui::ScrollArea::vertical()
                        .id_salt("track_list_scroll")
                        .auto_shrink([false, false])
                        .min_scrolled_height(150.0)
                        .max_height(210.0)
                        .show(ui, |ui| {
                            if self.tracks.is_empty() {
                                ui.label(
                                    egui::RichText::new(
                                        "No audio files found in this folder yet (.webm, .opus, .ogg, .mp3, .wav).",
                                    )
                                    .color(p.muted_text),
                                );
                            } else {
                                let tracks_len = self.tracks.len();
                                for i in 0..tracks_len {
                                    let name = format!(
                                        "  {}",
                                        self.track_names.get(i).cloned().unwrap_or_default()
                                    );
                                    let label = if i == self.selected_track {
                                        egui::RichText::new(name)
                                            .color(egui::Color32::WHITE)
                                    } else {
                                        egui::RichText::new(name).color(p.text)
                                    };
                                    let resp = ui.selectable_value(
                                        &mut self.selected_track,
                                        i,
                                        label,
                                    );
                                    if resp.changed() {
                                        self.selected_path =
                                            self.tracks.get(i).cloned();
                                    }
                                    if resp.double_clicked() {
                                        match self.player.play(Some(i)) {
                                            Ok(()) => {
                                                self.selected_path =
                                                    self.tracks.get(i).cloned();
                                                self.status_is_error = false;
                                                self.status = "Playing track.".into();
                                            }
                                            Err(e) => {
                                                self.status_is_error = true;
                                                self.status = format!("Playback error: {e}");
                                            }
                                        }
                                    }
                                }
                            }
                        });
                });

            ui.add_space(8.0);
            ui.horizontal(|ui| {
                let can_play = !self.tracks.is_empty() && !self.player.is_playing();
                if theme::accent_button_enabled(ui, p, Some("play"), "Play", can_play)
                    .clicked()
                {
                    match self.player.play(Some(self.selected_track)) {
                        Ok(()) => {
                            self.status_is_error = false;
                            self.status = "Playing.".into();
                        }
                        Err(e) => {
                            self.status_is_error = true;
                            self.status = format!("Playback error: {e}");
                        }
                    }
                }

                let pause_btn = egui::Button::image_and_text(
                    egui::Image::new(theme::icon_image_for("pause", p.is_dark))
                        .fit_to_exact_size(egui::Vec2::splat(18.0)),
                    "Pause",
                );
                if ui
                    .add_enabled(
                        self.player.state == crate::player::PlaybackState::Playing,
                        pause_btn,
                    )
                    .clicked()
                {
                    self.player.pause();
                    self.status_is_error = false;
                    self.status = "Paused.".into();
                }

                let stop_btn = egui::Button::image_and_text(
                    egui::Image::new(theme::icon_image_for("stop", p.is_dark))
                        .fit_to_exact_size(egui::Vec2::splat(18.0)),
                    "Stop",
                );
                if ui
                    .add_enabled(
                        self.player.state != crate::player::PlaybackState::Stopped,
                        stop_btn,
                    )
                    .clicked()
                {
                    self.player.stop();
                    self.status_is_error = false;
                    self.status = "Stopped.".into();
                }

                ui.separator();
                ui.label("Volume");
                if ui
                    .add(egui::Slider::new(&mut self.volume, 0.0..=1.0).show_value(false))
                    .changed()
                {
                    self.player.set_volume(self.volume);
                }
                ui.label(format!("{}%", (self.volume * 100.0).round() as u32));
            });

            if let Some(err) = self.player.backend_error().map(|s| s.to_string()) {
                ui.add_space(4.0);
                ui.label(
                    egui::RichText::new(format!("Audio backend unavailable: {err}"))
                        .color(p.error)
                        .small(),
                );
            }
        });
        ui.add_space(12.0);
    }
}

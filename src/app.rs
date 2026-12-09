//! App shell: three `egui` tabs with Win Vista (Frutiger Aero) + Metro themes.
//!
//! Tabs: **Stream Proxy**, **Connect 3DS**, **SD Sync & Player**.
//! All I/O (yt-dlp, HTTP to the 3DS, SD directory scans) runs on background
//! worker threads communicating over an `mpsc` channel so the UI never freezes.

use std::collections::VecDeque;
use std::path::PathBuf;
use std::sync::mpsc::{channel, Receiver, Sender};
use std::sync::Arc;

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
    Status(String),
    ProxyLog(String),
    YtDlpVersion(String),
    Tracks(Vec<PathBuf>),
    ConnectResult { ok: bool, message: String },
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
    selected_track: usize,
    player: PreviewPlayer,
    volume: f32,
    tx: Sender<WorkerMsg>,
    rx: Receiver<WorkerMsg>,
    ytdlp_version: String,
}

impl CompanionApp {
    pub fn new(cc: &eframe::CreationContext<'_>) -> Self {
        egui_extras::install_image_loaders(&cc.egui_ctx);

        let config = load_config(None);
        let (tx, rx) = channel::<WorkerMsg>();
        let cache_dir = config.cache_dir();

        let log_tx = tx.clone();
        let proxy_log_cb: Arc<dyn Fn(&str) + Send + Sync> = Arc::new(move |line: &str| {
            let _ = log_tx.send(WorkerMsg::ProxyLog(line.to_string()));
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
        let lan_ip = detect_lan_ip();

        let app = Self {
            download_url: String::new(),
            tracks: Vec::new(),
            selected_track: 0,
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
        };

        app.spawn_ytdlp_version_check();
        app.spawn_refresh_tracks();
        app
    }

    fn proxy_url(&self) -> String {
        self.proxy.proxy_url(&self.lan_ip)
    }

    fn save_config(&mut self) {
        self.config.port = self.proxy.port;
        let _ = self.config.save();
    }

    fn push_log(&mut self, line: String) {
        if self.proxy_logs.len() >= MAX_LOG_LINES {
            self.proxy_logs.pop_front();
        }
        self.proxy_logs.push_back(line);
    }

    fn spawn_ytdlp_version_check(&self) {
        let tx = self.tx.clone();
        std::thread::spawn(move || {
            let version = get_yt_dlp_version();
            let _ = tx.send(WorkerMsg::YtDlpVersion(version));
        });
    }

    fn spawn_refresh_tracks(&self) {
        let folder_str = self.config.download_folder.trim().to_string();
        if folder_str.is_empty() {
            return;
        }
        let tx = self.tx.clone();
        std::thread::spawn(move || {
            let tracks = list_audio_files(&PathBuf::from(folder_str));
            let _ = tx.send(WorkerMsg::Tracks(tracks));
        });
    }

    fn spawn_connect(&self) {
        let tx = self.tx.clone();
        let ip = self.config.last_3ds_ip.clone();
        let pin = self.pin.clone();
        let proxy_url = self.proxy_url();
        let token = self.config.proxy_token.clone();
        let include_proxy = self.config.include_proxy;
        let include_cookies = self.config.include_cookies;
        let source = self.config.cookie_source.clone();
        let cookies_path = self.cookies_txt_path.clone();
        std::thread::spawn(move || {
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
                        let _ = tx.send(WorkerMsg::ConnectResult {
                            ok: false,
                            message: format!("Cookie extraction failed: {e}"),
                        });
                        return;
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
            let _ = tx.send(WorkerMsg::ConnectResult {
                ok: result.ok,
                message: result.message,
            });
        });
    }

    fn spawn_download(&self) {
        let tx = self.tx.clone();
        let url = self.download_url.clone();
        let folder = PathBuf::from(self.config.download_folder.trim());
        std::thread::spawn(move || {
            let tx_log = tx.clone();
            let log = move |line: &str| {
                let _ = tx_log.send(WorkerMsg::Status(line.to_string()));
            };
            match download_tracks(&url, &folder, &log) {
                Ok(paths) => {
                    let _ = tx.send(WorkerMsg::Status(format!(
                        "Downloaded {} track(s) to {}",
                        paths.len(),
                        folder.display()
                    )));
                    let _ = tx.send(WorkerMsg::Tracks(list_audio_files(&folder)));
                }
                Err(e) => {
                    let _ = tx.send(WorkerMsg::Status(format!("Download failed: {e}")));
                }
            }
        });
    }

    fn spawn_ytdlp_update(&self) {
        let tx = self.tx.clone();
        std::thread::spawn(move || {
            let msg = update_yt_dlp();
            let ver = get_yt_dlp_version();
            let _ = tx.send(WorkerMsg::YtDlpVersion(ver));
            let _ = tx.send(WorkerMsg::ProxyLog(format!("yt-dlp update: {msg}")));
            let _ = tx.send(WorkerMsg::Status(format!("yt-dlp update: {msg}")));
        });
    }

    fn drain_worker(&mut self) {
        while let Ok(msg) = self.rx.try_recv() {
            match msg {
                WorkerMsg::Status(s) => {
                    self.status_is_error = s.to_ascii_lowercase().contains("failed")
                        || s.to_ascii_lowercase().contains("error");
                    self.status = s;
                }
                WorkerMsg::ProxyLog(line) => self.push_log(line),
                WorkerMsg::YtDlpVersion(v) => self.ytdlp_version = v,
                WorkerMsg::Tracks(t) => {
                    self.tracks = t;
                    if self.selected_track >= self.tracks.len() {
                        self.selected_track = 0;
                    }
                    self.player
                        .set_tracks(self.tracks.clone(), self.selected_track);
                }
                WorkerMsg::ConnectResult { ok, message } => {
                    self.connect_ok = Some(ok);
                    self.connect_status = message.clone();
                    self.status_is_error = !ok;
                    self.status = if ok {
                        format!("Connected to 3DS: {message}")
                    } else {
                        format!("Connect failed: {message}")
                    };
                }
            }
        }
    }

    fn toggle_theme(&mut self) {
        self.config.ui_theme = if self.config.ui_theme == "win_vista" {
            "metro".to_string()
        } else {
            "win_vista".to_string()
        };
        self.save_config();
    }

    fn apply_port_input(&mut self) -> bool {
        match self.port_input.trim().parse::<u16>() {
            Ok(p) if p > 0 => {
                self.proxy.port = p;
                self.config.port = p;
                self.save_config();
                true
            }
            _ => {
                self.status_is_error = true;
                self.status = "Port must be a number between 1 and 65535.".into();
                false
            }
        }
    }
}

impl eframe::App for CompanionApp {
    fn update(&mut self, ctx: &egui::Context, _frame: &mut eframe::Frame) {
        self.drain_worker();
        let p = theme::apply_visuals(ctx, &self.config.ui_theme);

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
        self.player.stop();
        if self.proxy.is_running() {
            self.proxy.stop();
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
        let btn = egui::Button::image_and_text(
            egui::Image::new(theme::icon_image(icon)).fit_to_exact_size(egui::Vec2::splat(18.0)),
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
            ui.horizontal(|ui| {
                let running = self.proxy.is_running();
                let status_text = if running {
                    format!("Running on {}", self.proxy_url())
                } else {
                    "Stopped".to_string()
                };
                let status_color = if running { p.success } else { p.muted_text };
                ui.label(egui::RichText::new("Status:").strong());
                ui.label(egui::RichText::new(status_text).color(status_color).strong());

                ui.add_space(10.0);
                if running {
                    if ui.button("Stop Proxy").clicked() {
                        self.proxy.stop();
                        self.status_is_error = false;
                        self.status = format!("Proxy stopped on {}", self.proxy_url());
                    }
                } else if theme::accent_button(ui, p, Some("proxy"), "Start Proxy").clicked() {
                    if self.apply_port_input() {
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
                }
            });

            ui.add_space(8.0);
            egui::Grid::new("proxy_settings_grid")
                .num_columns(3)
                .spacing([10.0, 8.0])
                .show(ui, |ui| {
                    ui.label("Port");
                    let port_resp = ui.add(
                        egui::TextEdit::singleline(&mut self.port_input).desired_width(90.0),
                    );
                    if port_resp.lost_focus() {
                        self.apply_port_input();
                    }
                    ui.label(
                        egui::RichText::new("Default 8787 (LAN only)")
                            .color(p.muted_text)
                            .small(),
                    );
                    ui.end_row();

                    ui.label("LAN IPv4");
                    ui.add(egui::TextEdit::singleline(&mut self.lan_ip).desired_width(180.0));
                    if ui.button("Re-detect").clicked() {
                        self.lan_ip = detect_lan_ip();
                    }
                    ui.end_row();

                    ui.label("Proxy URL");
                    let mut url_readonly = self.proxy_url();
                    ui.add_enabled(
                        false,
                        egui::TextEdit::singleline(&mut url_readonly).desired_width(280.0),
                    );
                    ui.label("");
                    ui.end_row();

                    ui.label("Proxy token");
                    let mut tok_display = self.config.proxy_token.clone();
                    ui.add_enabled(
                        false,
                        egui::TextEdit::singleline(&mut tok_display)
                            .password(!self.show_token)
                            .desired_width(280.0),
                    );
                    ui.horizontal(|ui| {
                        let toggle_txt = if self.show_token { "Hide" } else { "Show" };
                        if ui.button(toggle_txt).clicked() {
                            self.show_token = !self.show_token;
                        }
                        if ui.button("Regenerate").clicked() {
                            let new_token = self.config.regenerate_token();
                            self.proxy.token = new_token.to_string();
                            self.save_config();
                            self.push_log(
                                "Proxy token regenerated — reconnect the 3DS to apply.".into(),
                            );
                            self.status_is_error = false;
                            self.status = "New proxy token generated and saved.".into();
                        }
                    });
                    ui.end_row();
                });

            ui.add_space(8.0);
            ui.horizontal(|ui| {
                let mb = self.proxy.cache_size_bytes() as f64 / (1024.0 * 1024.0);
                ui.label(format!("Cache: {mb:.1} MB"));
                if ui.button("Clear Cache").clicked() {
                    let freed = self.proxy.clear_cache();
                    let msg = format!("Cache cleared ({freed} bytes freed).");
                    self.push_log(msg.clone());
                    self.status_is_error = false;
                    self.status = msg;
                }
                ui.separator();
                if ui.button("Update yt-dlp").clicked() {
                    self.spawn_ytdlp_update();
                    self.status_is_error = false;
                    self.status = "Updating yt-dlp in background...".into();
                }
                if ui.button("Check yt-dlp").clicked() {
                    self.ytdlp_version = "checking...".into();
                    self.spawn_ytdlp_version_check();
                }
            });
        });

        ui.add_space(10.0);
        theme::card_frame(p).show(ui, |ui| {
            ui.label(egui::RichText::new("Live Request Log").strong().color(p.primary));
            ui.add_space(4.0);
            egui::Frame::none()
                .fill(p.log_background)
                .stroke(egui::Stroke::new(1.0_f32, p.border))
                .rounding(egui::Rounding::same(4.0))
                .inner_margin(egui::Margin::same(8.0))
                .show(ui, |ui| {
                    egui::ScrollArea::vertical()
                        .id_salt("proxy_log_scroll")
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
    }

    fn connect_tab(&mut self, ui: &mut egui::Ui, p: &ThemePalette) {
        theme::card_frame(p).show(ui, |ui| {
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
                    if ui
                        .add(
                            egui::TextEdit::singleline(&mut self.config.last_3ds_ip)
                                .desired_width(180.0)
                                .hint_text("192.168.1.42"),
                        )
                        .lost_focus()
                    {
                        self.save_config();
                    }
                    ui.label(
                        egui::RichText::new("Shown on the 3DS screen")
                            .color(p.muted_text)
                            .small(),
                    );
                    ui.end_row();

                    ui.label("6-digit PIN");
                    ui.add(
                        egui::TextEdit::singleline(&mut self.pin)
                            .password(true)
                            .desired_width(120.0)
                            .hint_text("123456"),
                    );
                    ui.label(
                        egui::RichText::new("Single-use PIN on 3DS")
                            .color(p.muted_text)
                            .small(),
                    );
                    ui.end_row();

                    ui.label("Payload");
                    ui.vertical(|ui| {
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
                        ui.add(
                            egui::TextEdit::singleline(&mut self.cookies_txt_path)
                                .desired_width(300.0)
                                .hint_text("C:\\Users\\you\\Desktop\\cookies.txt"),
                        );
                        ui.label("");
                        ui.end_row();
                    }
                });

            ui.add_space(12.0);
            ui.horizontal(|ui| {
                if theme::accent_button(ui, p, Some("connect"), "Connect 3DS").clicked() {
                    self.save_config();
                    self.connect_ok = None;
                    self.connect_status = "Connecting to 3DS...".into();
                    self.spawn_connect();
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
    }

    fn player_tab(&mut self, ui: &mut egui::Ui, p: &ThemePalette) {
        theme::card_frame(p).show(ui, |ui| {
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
                    ui.add(
                        egui::TextEdit::singleline(&mut self.download_url)
                            .desired_width(380.0)
                            .hint_text("https://music.youtube.com/playlist?list=..."),
                    );
                    if theme::accent_button(ui, p, Some("download"), "Download").clicked() {
                        self.save_config();
                        if self.download_url.trim().is_empty() {
                            self.status_is_error = true;
                            self.status = "Paste a YouTube Music song or playlist URL first.".into();
                        } else if self.config.download_folder.trim().is_empty() {
                            self.status_is_error = true;
                            self.status = "Enter a download folder (e.g. D:\\music) first.".into();
                        } else {
                            self.spawn_download();
                            self.status_is_error = false;
                            self.status = "Downloading tracks in background...".into();
                        }
                    }
                    ui.end_row();

                    ui.label("Save to folder");
                    if ui
                        .add(
                            egui::TextEdit::singleline(&mut self.config.download_folder)
                                .desired_width(380.0)
                                .hint_text("D:\\music (3DS SD card)"),
                        )
                        .lost_focus()
                    {
                        self.save_config();
                    }
                    if ui.button("Refresh Tracks").clicked() {
                        self.save_config();
                        self.spawn_refresh_tracks();
                    }
                    ui.end_row();
                });
        });

        ui.add_space(10.0);
        theme::card_frame(p).show(ui, |ui| {
            ui.label(
                egui::RichText::new(format!("Local Tracks ({})", self.tracks.len()))
                    .strong()
                    .color(p.primary),
            );
            ui.add_space(4.0);

            egui::Frame::none()
                .fill(p.log_background)
                .stroke(egui::Stroke::new(1.0_f32, p.border))
                .rounding(egui::Rounding::same(4.0))
                .inner_margin(egui::Margin::same(6.0))
                .show(ui, |ui| {
                    egui::ScrollArea::vertical()
                        .id_salt("track_list_scroll")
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
                                let tracks_snapshot = self.tracks.clone();
                                for (i, t) in tracks_snapshot.iter().enumerate() {
                                    let name = t
                                        .file_name()
                                        .map(|n| n.to_string_lossy().to_string())
                                        .unwrap_or_default();
                                    let resp = ui.selectable_value(
                                        &mut self.selected_track,
                                        i,
                                        name,
                                    );
                                    if resp.double_clicked() {
                                        match self.player.play(Some(i)) {
                                            Ok(()) => {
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
                let play_btn = egui::Button::image_and_text(
                    egui::Image::new(theme::icon_image("play"))
                        .fit_to_exact_size(egui::Vec2::splat(18.0)),
                    "Play",
                );
                if ui.add(play_btn).clicked() {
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
                    egui::Image::new(theme::icon_image("pause"))
                        .fit_to_exact_size(egui::Vec2::splat(18.0)),
                    "Pause",
                );
                if ui.add(pause_btn).clicked() {
                    self.player.pause();
                    self.status_is_error = false;
                    self.status = "Paused.".into();
                }

                let stop_btn = egui::Button::image_and_text(
                    egui::Image::new(theme::icon_image("stop"))
                        .fit_to_exact_size(egui::Vec2::splat(18.0)),
                    "Stop",
                );
                if ui.add(stop_btn).clicked() {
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
                        .color(p.muted_text)
                        .small(),
                );
            }
        });
    }
}

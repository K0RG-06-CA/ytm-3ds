//! App shell: three `egui` tabs with background worker threads.
//!
//! Tabs: **Stream Proxy**, **Connect 3DS**, **SD Sync & Player**.
//! Long work (yt-dlp, HTTP to the 3DS) runs on worker threads and
//! reports back over an `mpsc` channel, so the UI never freezes.
//! Visual styling is Phase 2; all colors/fonts live in [`crate::theme`].

use std::path::PathBuf;
use std::sync::mpsc::{channel, Receiver, Sender};

use eframe::egui;

use crate::config::{load_config, AppConfig, COOKIE_SOURCES};
use crate::connect3ds::send_connect;
use crate::cookies::extract_cookie_header;
use crate::downloader::download_tracks;
use crate::network::detect_lan_ip;
use crate::player::{list_audio_files, PreviewPlayer};
use crate::proxy::{get_yt_dlp_version, update_yt_dlp, StreamProxy};
use crate::theme;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Tab {
    Proxy,
    Connect,
    Player,
}

enum WorkerMsg {
    Status(String),
    Tracks(Vec<PathBuf>),
}

pub struct CompanionApp {
    config: AppConfig,
    proxy: StreamProxy,
    tab: Tab,
    status: String,
    lan_ip: String,
    pin: String,
    cookies_txt_path: String,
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
    pub fn new(_cc: &eframe::CreationContext<'_>) -> Self {
        let config = load_config(None);
        let (tx, rx) = channel::<WorkerMsg>();
        let cache_dir = config.cache_dir();
        let proxy = StreamProxy::new(
            "0.0.0.0",
            config.port,
            &config.proxy_token.clone(),
            cache_dir,
            None,
            None,
        );
        let lan_ip = detect_lan_ip();
        Self {
            download_url: String::new(),
            tracks: Vec::new(),
            selected_track: 0,
            player: PreviewPlayer::new(),
            volume: 0.8,
            config,
            proxy,
            tab: Tab::Proxy,
            status: "Ready.".into(),
            lan_ip,
            pin: String::new(),
            cookies_txt_path: String::new(),
            tx,
            rx,
            ytdlp_version: get_yt_dlp_version(),
        }
    }

    fn proxy_url(&self) -> String {
        self.proxy.proxy_url(&self.lan_ip)
    }

    fn save_config(&mut self) {
        self.config.port = self.proxy.port;
        let _ = self.config.save();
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
                        let _ = tx.send(WorkerMsg::Status(format!(
                            "cookie extraction failed (continuing without): {e}"
                        )));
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
            let prefix = if result.ok { "OK" } else { "Failed" };
            let _ = tx.send(WorkerMsg::Status(format!(
                "{prefix}: {}",
                result.message
            )));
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
                        "downloaded {} track(s)",
                        paths.len()
                    )));
                    let _ = tx.send(WorkerMsg::Tracks(list_audio_files(&folder)));
                }
                Err(e) => {
                    let _ = tx.send(WorkerMsg::Status(format!("download failed: {e}")));
                }
            }
        });
    }

    fn spawn_ytdlp_update(&self) {
        let tx = self.tx.clone();
        std::thread::spawn(move || {
            let msg = update_yt_dlp();
            let _ = tx.send(WorkerMsg::Status(format!("yt-dlp update: {msg}")));
        });
    }

    fn drain_worker(&mut self) {
        while let Ok(msg) = self.rx.try_recv() {
            match msg {
                WorkerMsg::Status(s) => self.status = s,
                WorkerMsg::Tracks(t) => {
                    self.tracks = t;
                    if self.selected_track >= self.tracks.len() {
                        self.selected_track = 0;
                    }
                    self.player.set_tracks(self.tracks.clone(), self.selected_track);
                }
            }
        }
    }
}

impl eframe::App for CompanionApp {
    fn update(&mut self, ctx: &egui::Context, _frame: &mut eframe::Frame) {
        self.drain_worker();
        let palette = theme::palette_for(&self.config.ui_theme);

        // Apply the (Phase 1 flat-color) palette as egui visuals.
        let mut visuals = egui::Visuals::light();
        visuals.panel_fill = palette.panel_background;
        visuals.window_fill = palette.window_background;
        visuals.widgets.noninteractive.bg_fill = palette.panel_background;
        visuals.selection.bg_fill = palette.primary;
        ctx.set_visuals(visuals);

        egui::TopBottomPanel::top("tabs").show(ctx, |ui| {
            ui.horizontal(|ui| {
                ui.selectable_value(&mut self.tab, Tab::Proxy, "Stream Proxy");
                ui.selectable_value(&mut self.tab, Tab::Connect, "Connect 3DS");
                ui.selectable_value(&mut self.tab, Tab::Player, "SD Sync & Player");
                ui.separator();
                ui.label(format!("yt-dlp: {}", self.ytdlp_version));
            });
        });

        egui::CentralPanel::default().show(ctx, |ui| {
            match self.tab {
                Tab::Proxy => self.proxy_tab(ui),
                Tab::Connect => self.connect_tab(ui),
                Tab::Player => self.player_tab(ui),
            }
            ui.separator();
            ui.label(&self.status);
        });
        ctx.request_repaint_after(std::time::Duration::from_millis(200));
    }
}

impl CompanionApp {
    fn proxy_tab(&mut self, ui: &mut egui::Ui) {
        ui.heading("Stream Proxy");
        ui.label("The 3DS streams audio through this local proxy (port 8787 by default).");
        ui.horizontal(|ui| {
            ui.label("Port:");
            let mut port_text = self.proxy.port.to_string();
            if ui.text_edit_singleline(&mut port_text).lost_focus() {
                if let Ok(p) = port_text.parse::<u16>() {
                    if p > 0 {
                        self.proxy.port = p;
                        self.config.port = p;
                        self.save_config();
                    }
                }
            }
        });
        ui.horizontal(|ui| {
            ui.label("LAN IP:");
            ui.text_edit_singleline(&mut self.lan_ip);
            if ui.button("Detect").clicked() {
                self.lan_ip = detect_lan_ip();
            }
        });
        ui.label(format!("Proxy URL: {}", self.proxy_url()));
        ui.horizontal(|ui| {
            ui.label("Token:");
            ui.label(&self.config.proxy_token);
            if ui.button("Regenerate token").clicked() {
                let new_token = self.config.regenerate_token();
                self.proxy.token = new_token.to_string();
                self.save_config();
                self.status = "New proxy token generated and saved.".into();
            }
        });
        ui.horizontal(|ui| {
            if self.proxy.is_running() {
                if ui.button("Stop proxy").clicked() {
                    self.proxy.stop();
                    self.status =
                        format!("Proxy stopped on {}", self.proxy_url());
                }
            } else if ui.button("Start proxy").clicked() {
                match self.proxy.start() {
                    Ok(()) => {
                        self.status = format!("Proxy listening at {}", self.proxy_url());
                    }
                    Err(e) => self.status = format!("Proxy failed to start: {e}"),
                }
            }
        });
        let mb = self.proxy.cache_size_bytes() as f64 / (1024.0 * 1024.0);
        ui.label(format!("Cache size: {mb:.1} MB"));
        ui.horizontal(|ui| {
            if ui.button("Clear cache").clicked() {
                let freed = self.proxy.clear_cache();
                self.status = format!("Cache cleared ({freed} bytes freed).");
            }
            if ui.button("Update yt-dlp").clicked() {
                self.spawn_ytdlp_update();
                self.status = "Updating yt-dlp in background...".into();
            }
            if ui.button("Check yt-dlp version").clicked() {
                self.ytdlp_version = get_yt_dlp_version();
            }
        });
    }

    fn connect_tab(&mut self, ui: &mut egui::Ui) {
        ui.heading("Connect 3DS");
        ui.label("Send the 1-click login POST (PIN + proxy + cookies) to the 3DS.");
        ui.horizontal(|ui| {
            ui.label("3DS IP:");
            if ui.text_edit_singleline(&mut self.config.last_3ds_ip).lost_focus() {
                self.save_config();
            }
        });
        ui.horizontal(|ui| {
            ui.label("PIN (6 digits):");
            ui.text_edit_singleline(&mut self.pin);
        });
        ui.horizontal(|ui| {
            if ui.checkbox(&mut self.config.include_proxy, "Include proxy URL + token").changed() {
                self.save_config();
            }
            if ui.checkbox(&mut self.config.include_cookies, "Include YouTube cookies").changed() {
                self.save_config();
            }
        });
        ui.horizontal(|ui| {
            ui.label("Cookie source:");
            egui::ComboBox::from_id_salt("cookie_source")
                .selected_text(self.config.cookie_source.clone())
                .show_ui(ui, |ui| {
                    for s in COOKIE_SOURCES {
                        ui.selectable_value(&mut self.config.cookie_source, s.to_string(), s);
                    }
                });
        });
        if self.config.cookie_source == "cookies.txt" {
            ui.horizontal(|ui| {
                ui.label("cookies.txt path:");
                ui.text_edit_singleline(&mut self.cookies_txt_path);
            });
        }
        ui.horizontal(|ui| {
            ui.label("Theme:");
            egui::ComboBox::from_id_salt("ui_theme")
                .selected_text(self.config.ui_theme.clone())
                .show_ui(ui, |ui| {
                    ui.selectable_value(&mut self.config.ui_theme, "win_vista".to_string(), "win_vista");
                    ui.selectable_value(&mut self.config.ui_theme, "metro".to_string(), "metro");
                });
        });
        let _ = ui.button("Save settings").clicked().then(|| self.save_config());
        if ui.button("Connect").clicked() {
            self.save_config();
            self.spawn_connect();
            self.status = "Connecting in background...".into();
        }
    }

    fn player_tab(&mut self, ui: &mut egui::Ui) {
        ui.heading("SD Sync & Player");
        ui.label("Download a YouTube Music track/playlist to your SD folder, then preview locally.");
        ui.horizontal(|ui| {
            ui.label("URL:");
            ui.text_edit_singleline(&mut self.download_url);
        });
        ui.horizontal(|ui| {
            ui.label("Download folder:");
            if ui.text_edit_singleline(&mut self.config.download_folder).lost_focus() {
                self.save_config();
            }
        });
        ui.horizontal(|ui| {
            if ui.button("Download").clicked() {
                self.save_config();
                if self.config.download_folder.trim().is_empty() {
                    self.status = "Choose a download folder first.".into();
                } else {
                    self.spawn_download();
                    self.status = "Downloading in background...".into();
                }
            }
            if ui.button("Refresh list").clicked() {
                let folder = PathBuf::from(self.config.download_folder.trim());
                self.tracks = list_audio_files(&folder);
                self.player.set_tracks(self.tracks.clone(), self.selected_track);
            }
        });
        ui.separator();
        if self.tracks.is_empty() {
            ui.label("No local audio files listed yet.");
        } else {
            egui::ScrollArea::vertical().max_height(220.0).show(ui, |ui| {
                for (i, t) in self.tracks.clone().iter().enumerate() {
                    let name = t
                        .file_name()
                        .map(|n| n.to_string_lossy().to_string())
                        .unwrap_or_default();
                    ui.selectable_value(&mut self.selected_track, i, name);
                }
            });
        }
        ui.horizontal(|ui| {
            if ui.button("Play").clicked() {
                match self.player.play(Some(self.selected_track)) {
                    Ok(()) => self.status = "Playing.".into(),
                    Err(e) => self.status = format!("Playback error: {e}"),
                }
            }
            if ui.button("Pause").clicked() {
                self.player.pause();
                self.status = "Paused.".into();
            }
            if ui.button("Stop").clicked() {
                self.player.stop();
                self.status = "Stopped.".into();
            }
        });
        ui.horizontal(|ui| {
            ui.label("Volume:");
            if ui
                .add(egui::Slider::new(&mut self.volume, 0.0..=1.0).text(""))
                .changed()
            {
                self.player.set_volume(self.volume);
            }
        });
        if let Some(err) = self.player.backend_error().map(|s| s.to_string()) {
            ui.label(format!("Audio backend: {err}"));
        }
    }
}

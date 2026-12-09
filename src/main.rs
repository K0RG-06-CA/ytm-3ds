//! YTM-3DS Companion entry point.
#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

use ytm_3ds_companion::app::CompanionApp;
use ytm_3ds_companion::theme;

fn main() -> eframe::Result<()> {
    let mut viewport = egui::ViewportBuilder::default()
        .with_inner_size(theme::WINDOW_DEFAULT_SIZE)
        .with_min_inner_size(theme::WINDOW_MIN_SIZE)
        .with_title("YTM-3DS Companion");

    if let Some(icon) = theme::load_window_icon() {
        viewport = viewport.with_icon(icon);
    }

    let options = eframe::NativeOptions {
        viewport,
        ..Default::default()
    };
    eframe::run_native(
        "YTM-3DS Companion",
        options,
        Box::new(|cc| Ok(Box::new(CompanionApp::new(cc)))),
    )
}

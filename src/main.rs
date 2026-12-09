//! YTM-3DS Companion entry point (Phase 1 Rust skeleton).

use ytm_3ds_companion::app::CompanionApp;
use ytm_3ds_companion::theme;

fn main() -> eframe::Result<()> {
    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default()
            .with_inner_size(theme::WINDOW_DEFAULT_SIZE)
            .with_min_inner_size(theme::WINDOW_MIN_SIZE)
            .with_title("YTM-3DS Companion"),
        ..Default::default()
    };
    eframe::run_native(
        "YTM-3DS Companion",
        options,
        Box::new(|cc| Ok(Box::new(CompanionApp::new(cc)))),
    )
}

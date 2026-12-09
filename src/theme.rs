//! Theme seam (Phase 2 attaches the Win Vista / Frutiger Aero styling here).
//!
//! Phase 1 keeps plain palette colors only. All colors, fonts, spacing,
//! and asset paths live in this module so Phase 2 needs no other changes.

use std::path::PathBuf;

use egui::Color32;

/// Icon file stems present in `assets/icons/` (20x20 PNGs for Phase 2).
pub const ICON_NAMES: [&str; 7] = ["proxy", "connect", "download", "play", "pause", "stop", "sync"];

// Font / spacing constants (Phase 2 styling consumes these).
pub const FONT_SIZE_BODY: f32 = 14.0;
pub const FONT_SIZE_TITLE: f32 = 20.0;
pub const SPACING_ITEM: f32 = 8.0;
pub const WINDOW_DEFAULT_SIZE: [f32; 2] = [900.0, 600.0];
pub const WINDOW_MIN_SIZE: [f32; 2] = [640.0, 440.0];

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ThemePalette {
    pub name: &'static str,
    pub window_background: Color32,
    pub panel_background: Color32,
    pub primary: Color32,
    pub accent: Color32,
    pub text: Color32,
    pub muted_text: Color32,
    pub border: Color32,
    pub error: Color32,
    pub success: Color32,
}

/// Win Vista palette placeholder (Phase 1: flat colors only).
pub const WIN_VISTA: ThemePalette = ThemePalette {
    name: "win_vista",
    window_background: Color32::from_rgb(240, 244, 248),
    panel_background: Color32::from_rgb(255, 255, 255),
    primary: Color32::from_rgb(43, 99, 163),
    accent: Color32::from_rgb(80, 170, 220),
    text: Color32::from_rgb(24, 32, 40),
    muted_text: Color32::from_rgb(96, 110, 124),
    border: Color32::from_rgb(180, 196, 212),
    error: Color32::from_rgb(178, 34, 34),
    success: Color32::from_rgb(34, 120, 60),
};

/// Metro palette placeholder (Phase 1: flat colors only).
pub const METRO: ThemePalette = ThemePalette {
    name: "metro",
    window_background: Color32::from_rgb(24, 24, 24),
    panel_background: Color32::from_rgb(32, 32, 32),
    primary: Color32::from_rgb(0, 120, 215),
    accent: Color32::from_rgb(80, 80, 80),
    text: Color32::from_rgb(240, 240, 240),
    muted_text: Color32::from_rgb(160, 160, 160),
    border: Color32::from_rgb(70, 70, 70),
    error: Color32::from_rgb(220, 80, 80),
    success: Color32::from_rgb(60, 190, 100),
};

/// Palette for a persisted theme name; unknown names fall back to Win Vista.
pub fn palette_for(theme: &str) -> &'static ThemePalette {
    match theme {
        "metro" => &METRO,
        _ => &WIN_VISTA,
    }
}

/// Resolve the `assets/` directory: exe dir, then cwd, then manifest dir.
pub fn assets_dir() -> PathBuf {
    let manifest = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("assets");
    let mut candidates: Vec<PathBuf> = Vec::new();
    if let Ok(exe) = std::env::current_exe() {
        if let Some(dir) = exe.parent() {
            candidates.push(dir.join("assets"));
        }
    }
    if let Ok(cwd) = std::env::current_dir() {
        candidates.push(cwd.join("assets"));
    }
    candidates.push(manifest.clone());
    for c in candidates {
        if c.is_dir() {
            return c;
        }
    }
    manifest
}

pub fn asset_path(rel: &str) -> PathBuf {
    assets_dir().join(rel)
}

pub fn icon_png_path(name: &str) -> Option<PathBuf> {
    let p = asset_path(&format!("icons/{name}.png"));
    p.is_file().then_some(p)
}

pub fn background_path(name: &str) -> Option<PathBuf> {
    let p = asset_path(&format!("backgrounds/{name}.png"));
    p.is_file().then_some(p)
}

pub fn app_icon_png_path() -> Option<PathBuf> {
    let p = asset_path("icons/app_icon.png");
    p.is_file().then_some(p)
}

pub fn app_icon_ico_path() -> Option<PathBuf> {
    let p = asset_path("icons/app_icon.ico");
    p.is_file().then_some(p)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn palettes_and_fallback() {
        assert_eq!(palette_for("win_vista").name, "win_vista");
        assert_eq!(palette_for("metro").name, "metro");
        assert_eq!(palette_for("unknown").name, "win_vista");
        assert_ne!(WIN_VISTA.window_background, METRO.window_background);
    }

    #[test]
    fn assets_present() {
        assert!(assets_dir().is_dir(), "{}", assets_dir().display());
        assert!(app_icon_png_path().is_some(), "missing app_icon.png");
        assert!(app_icon_ico_path().is_some(), "missing app_icon.ico");
        assert!(
            background_path("aurora_header").is_some(),
            "missing aurora_header.png"
        );
        for name in ICON_NAMES {
            assert!(icon_png_path(name).is_some(), "missing {name}.png");
        }
    }
}

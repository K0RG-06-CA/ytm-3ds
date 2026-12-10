//! Theme & asset layer — Win Vista (Frutiger Aero) + Metro live toggle.
//!
//! All colors, fonts, spacing, embedded PNG artwork, and custom glass
//! painters live here so feature code stays clean and theme-agnostic.

use std::path::PathBuf;

use egui::{Color32, FontId, Image, ImageSource, Margin, Pos2, Rect, Rounding, Sense, Stroke, Vec2};

/// Icon file stems present in `assets/icons/` (20x20 glossy Frutiger Aero PNGs).
pub const ICON_NAMES: [&str; 7] = ["proxy", "connect", "download", "play", "pause", "stop", "sync"];

pub const FONT_SIZE_BODY: f32 = 14.0;
pub const FONT_SIZE_TITLE: f32 = 21.0;
pub const HEADER_HEIGHT: f32 = 74.0;
pub const SPACING_ITEM: f32 = 8.0;
pub const WINDOW_DEFAULT_SIZE: [f32; 2] = [980.0, 560.0];
pub const WINDOW_MIN_SIZE: [f32; 2] = [740.0, 500.0];

// Embedded PNG artwork so the standalone Windows .exe needs no external files.
pub const AURORA_HEADER_IMAGE: ImageSource<'static> =
    egui::include_image!("../assets/backgrounds/aurora_header.png");
pub const APP_ICON_IMAGE: ImageSource<'static> =
    egui::include_image!("../assets/icons/app_icon.png");
const APP_ICON_PNG_BYTES: &[u8] = include_bytes!("../assets/icons/app_icon.png");

/// Return an embedded `egui::ImageSource` for one of [`ICON_NAMES`]
/// (glossy Frutiger Aero artwork for Vista).
pub fn icon_image(name: &str) -> ImageSource<'static> {
    match name {
        "proxy" => egui::include_image!("../assets/icons/proxy.png"),
        "connect" => egui::include_image!("../assets/icons/connect.png"),
        "sync" => egui::include_image!("../assets/icons/sync.png"),
        "download" => egui::include_image!("../assets/icons/download.png"),
        "play" => egui::include_image!("../assets/icons/play.png"),
        "pause" => egui::include_image!("../assets/icons/pause.png"),
        "stop" => egui::include_image!("../assets/icons/stop.png"),
        _ => APP_ICON_IMAGE,
    }
}

/// Theme-aware icon: flat monochrome set for dark (Metro), glossy else.
pub fn icon_image_for(name: &str, dark: bool) -> ImageSource<'static> {
    if !dark {
        return icon_image(name);
    }
    match name {
        "proxy" => egui::include_image!("../assets/icons/flat/proxy.png"),
        "connect" => egui::include_image!("../assets/icons/flat/connect.png"),
        "sync" => egui::include_image!("../assets/icons/flat/sync.png"),
        "download" => egui::include_image!("../assets/icons/flat/download.png"),
        "play" => egui::include_image!("../assets/icons/flat/play.png"),
        "pause" => egui::include_image!("../assets/icons/flat/pause.png"),
        "stop" => egui::include_image!("../assets/icons/flat/stop.png"),
        _ => APP_ICON_IMAGE,
    }
}

/// Decode the embedded 48x48 Frutiger Aero app icon for the OS window chrome.
pub fn load_window_icon() -> Option<egui::IconData> {
    let img = image::load_from_memory(APP_ICON_PNG_BYTES).ok()?.to_rgba8();
    let (width, height) = img.dimensions();
    Some(egui::IconData {
        rgba: img.into_raw(),
        width,
        height,
    })
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ThemePalette {
    pub name: &'static str,
    pub is_dark: bool,
    pub window_background: Color32,
    pub panel_background: Color32,
    pub card_background: Color32,
    pub input_background: Color32,
    pub log_background: Color32,
    pub primary: Color32,
    pub primary_hover: Color32,
    pub accent: Color32,
    pub text: Color32,
    pub muted_text: Color32,
    pub border: Color32,
    pub glass_highlight: Color32,
    pub header_bg: Color32,
    pub header_fg: Color32,
    pub header_sub_fg: Color32,
    pub tab_inactive_bg: Color32,
    pub tab_active_bg: Color32,
    pub error: Color32,
    pub success: Color32,
}

/// Win Vista (Frutiger Aero) palette matching YTM-3DS.
pub const WIN_VISTA: ThemePalette = ThemePalette {
    name: "win_vista",
    is_dark: false,
    window_background: Color32::from_rgb(230, 241, 250),
    panel_background: Color32::from_rgb(230, 241, 250),
    card_background: Color32::from_rgb(247, 251, 255),
    input_background: Color32::from_rgb(255, 255, 255),
    log_background: Color32::from_rgb(251, 253, 255),
    primary: Color32::from_rgb(12, 114, 200),
    primary_hover: Color32::from_rgb(9, 92, 163),
    accent: Color32::from_rgb(56, 158, 226),
    text: Color32::from_rgb(14, 36, 56),
    muted_text: Color32::from_rgb(46, 72, 98),
    border: Color32::from_rgb(138, 175, 212),
    glass_highlight: Color32::from_rgb(234, 246, 255),
    header_bg: Color32::from_rgb(11, 79, 138),
    header_fg: Color32::from_rgb(255, 255, 255),
    header_sub_fg: Color32::from_rgb(216, 238, 255),
    tab_inactive_bg: Color32::from_rgb(207, 227, 245),
    tab_active_bg: Color32::from_rgb(247, 251, 255),
    error: Color32::from_rgb(192, 57, 43),
    success: Color32::from_rgb(14, 122, 62),
};

/// Crisp dark Metro palette.
pub const METRO: ThemePalette = ThemePalette {
    name: "metro",
    is_dark: true,
    window_background: Color32::from_rgb(24, 24, 24),
    panel_background: Color32::from_rgb(24, 24, 24),
    card_background: Color32::from_rgb(34, 34, 34),
    input_background: Color32::from_rgb(44, 44, 44),
    log_background: Color32::from_rgb(18, 18, 18),
    primary: Color32::from_rgb(56, 178, 242),
    primary_hover: Color32::from_rgb(40, 150, 215),
    accent: Color32::from_rgb(27, 161, 226),
    text: Color32::from_rgb(242, 242, 242),
    muted_text: Color32::from_rgb(188, 188, 188),
    border: Color32::from_rgb(68, 68, 68),
    glass_highlight: Color32::from_rgb(56, 56, 56),
    header_bg: Color32::from_rgb(18, 18, 18),
    header_fg: Color32::from_rgb(255, 255, 255),
    header_sub_fg: Color32::from_rgb(196, 196, 196),
    tab_inactive_bg: Color32::from_rgb(36, 36, 36),
    tab_active_bg: Color32::from_rgb(48, 48, 48),
    error: Color32::from_rgb(235, 96, 96),
    success: Color32::from_rgb(66, 200, 114),
};

/// Palette for a persisted theme name; unknown names fall back to Win Vista.
pub fn palette_for(theme: &str) -> &'static ThemePalette {
    match theme {
        "metro" => &METRO,
        _ => &WIN_VISTA,
    }
}

/// Apply full `egui` visuals and spacing for the active theme.
pub fn apply_visuals(ctx: &egui::Context, theme_name: &str) -> &'static ThemePalette {
    let p = palette_for(theme_name);
    let is_vista = p.name == "win_vista";
    let rounding = if is_vista {
        Rounding::same(6.0)
    } else {
        Rounding::same(2.0)
    };

    let mut visuals = if p.is_dark {
        egui::Visuals::dark()
    } else {
        egui::Visuals::light()
    };

    visuals.window_fill = p.window_background;
    visuals.panel_fill = p.panel_background;
    visuals.extreme_bg_color = p.input_background;
    visuals.faint_bg_color = p.card_background;
    visuals.override_text_color = Some(p.text);

    visuals.selection.bg_fill = p.primary;
    visuals.selection.stroke = Stroke::new(1.0_f32, Color32::WHITE);

    visuals.widgets.noninteractive.bg_fill = p.card_background;
    visuals.widgets.noninteractive.weak_bg_fill = p.card_background;
    visuals.widgets.noninteractive.bg_stroke = Stroke::new(1.0_f32, p.border);
    visuals.widgets.noninteractive.fg_stroke = Stroke::new(1.0_f32, p.text);
    visuals.widgets.noninteractive.rounding = rounding;

    visuals.widgets.inactive.bg_fill = if p.is_dark {
        // Slider groove + inactive controls must separate from dark cards.
        Color32::from_rgb(64, 64, 64)
    } else {
        // Vista slider groove must separate from near-white cards.
        Color32::from_rgb(178, 205, 232)
    };
    visuals.widgets.inactive.weak_bg_fill = p.tab_inactive_bg;
    visuals.window_rounding = rounding;
    visuals.widgets.inactive.bg_stroke = Stroke::new(1.0_f32, p.border);
    visuals.widgets.inactive.fg_stroke = Stroke::new(1.0_f32, p.text);
    visuals.widgets.inactive.rounding = rounding;

    visuals.widgets.hovered.bg_fill = if is_vista {
        p.glass_highlight
    } else {
        p.tab_active_bg
    };
    visuals.widgets.hovered.weak_bg_fill = visuals.widgets.hovered.bg_fill;
    visuals.widgets.hovered.bg_stroke = Stroke::new(1.2_f32, p.primary);
    visuals.widgets.hovered.fg_stroke = Stroke::new(1.0_f32, p.text);
    visuals.widgets.hovered.rounding = rounding;

    visuals.widgets.active.bg_fill = p.primary;
    visuals.widgets.active.weak_bg_fill = p.primary;
    visuals.widgets.active.bg_stroke = Stroke::new(1.2_f32, p.primary_hover);
    visuals.widgets.active.fg_stroke = Stroke::new(1.0_f32, Color32::WHITE);
    visuals.widgets.active.rounding = rounding;

    ctx.set_visuals(visuals);

    let mut style = (*ctx.style()).clone();
    style.spacing.item_spacing = Vec2::new(SPACING_ITEM, SPACING_ITEM);
    style.spacing.button_padding = Vec2::new(12.0, 6.0);
    style.text_styles.insert(
        egui::TextStyle::Body,
        egui::FontId::proportional(FONT_SIZE_BODY),
    );
    ctx.set_style(style);

    p
}

/// Inner-panel rounding that follows the active theme (Vista glossy 6px,
/// Metro square 2px) instead of a hardcoded radius.
pub fn inner_rounding(p: &ThemePalette) -> Rounding {
    if p.name == "win_vista" {
        Rounding::same(6.0)
    } else {
        Rounding::same(2.0)
    }
}

/// Framed glass card container for grouping controls within each tab.
pub fn card_frame(p: &ThemePalette) -> egui::Frame {
    let rounding = if p.name == "win_vista" {
        Rounding::same(8.0)
    } else {
        Rounding::same(2.0)
    };
    egui::Frame::none()
        .fill(p.card_background)
        .stroke(Stroke::new(1.0_f32, p.border))
        .rounding(rounding)
        .inner_margin(Margin::same(12.0))
}

/// Primary accent button styled for Win Vista Aero or Metro.
pub fn accent_button(
    ui: &mut egui::Ui,
    p: &ThemePalette,
    icon_name: Option<&str>,
    label: &str,
) -> egui::Response {
    accent_button_enabled(ui, p, icon_name, label, true)
}

/// Accent button with an enabled flag (dimmed + non-interactive when off).
pub fn accent_button_enabled(
    ui: &mut egui::Ui,
    p: &ThemePalette,
    icon_name: Option<&str>,
    label: &str,
    enabled: bool,
) -> egui::Response {
    let mut btn = match icon_name {
        Some(name) => egui::Button::image_and_text(
            Image::new(icon_image_for(name, p.is_dark)).fit_to_exact_size(Vec2::splat(18.0)),
            egui::RichText::new(label).color(Color32::WHITE).strong(),
        ),
        None => egui::Button::new(egui::RichText::new(label).color(Color32::WHITE).strong()),
    };
    btn = btn
        .fill(p.primary)
        .stroke(Stroke::new(1.0_f32, p.primary_hover))
        .rounding(if p.name == "win_vista" {
            Rounding::same(6.0)
        } else {
            Rounding::same(2.0)
        });
    ui.add_enabled(enabled, btn)
}

/// Render the top Aurora glass (Win Vista) or flat Metro header banner.
/// Returns `true` if the user clicked the live Theme toggle button.
pub fn show_header_banner(ui: &mut egui::Ui, p: &ThemePalette) -> bool {
    let is_vista = p.name == "win_vista";
    let (rect, _resp) = ui.allocate_exact_size(
        Vec2::new(ui.available_width(), HEADER_HEIGHT),
        Sense::hover(),
    );

    let painter = ui.painter_at(rect);
    painter.rect_filled(rect, Rounding::ZERO, p.header_bg);

    if is_vista {
        // Draw the raytraced Vista Aurora backdrop stretched across the banner.
        Image::new(AURORA_HEADER_IMAGE)
            .maintain_aspect_ratio(false)
            .paint_at(ui, rect);
        // Subtle top glass sheen + bottom rim lines.
        let sheen_rect = Rect::from_min_max(
            rect.min,
            Pos2::new(rect.max.x, rect.min.y + rect.height() * 0.42),
        );
        painter.rect_filled(
            sheen_rect,
            Rounding::ZERO,
            Color32::from_rgba_unmultiplied(255, 255, 255, 26),
        );
        painter.line_segment(
            [
                Pos2::new(rect.min.x, rect.max.y - 2.0),
                Pos2::new(rect.max.x, rect.max.y - 2.0),
            ],
            Stroke::new(1.0_f32, p.glass_highlight),
        );
        painter.line_segment(
            [
                Pos2::new(rect.min.x, rect.max.y - 1.0),
                Pos2::new(rect.max.x, rect.max.y - 1.0),
            ],
            Stroke::new(1.0_f32, p.border),
        );
    } else {
        painter.line_segment(
            [
                Pos2::new(rect.min.x, rect.max.y - 1.0),
                Pos2::new(rect.max.x, rect.max.y - 1.0),
            ],
            Stroke::new(2.0_f32, p.primary),
        );
    }

    // App icon (48x48) on left
    let icon_rect = Rect::from_min_size(
        Pos2::new(rect.min.x + 14.0, rect.center().y - 24.0),
        Vec2::splat(48.0),
    );
    Image::new(APP_ICON_IMAGE).paint_at(ui, icon_rect);

    // Title & subtitle. Vista aurora is bright at the top, so Vista uses
    // dark navy text with a light halo shadow (Metro keeps light-on-dark).
    let text_x = rect.min.x + 74.0;
    let title_pos = Pos2::new(text_x, rect.min.y + 15.0);
    let (title_color, sub_color) = if is_vista {
        (
            Color32::from_rgb(8, 32, 56),
            Color32::from_rgb(8, 32, 56),
        )
    } else {
        (p.header_fg, p.header_sub_fg)
    };
    if is_vista {
        // Light halo only behind the large title; the small subtitle
        // stays plain dark text for maximum contrast at 12.5px.
        painter.text(
            title_pos + Vec2::new(1.0, 1.5),
            egui::Align2::LEFT_TOP,
            "YTM-3DS Companion",
            FontId::proportional(FONT_SIZE_TITLE),
            Color32::from_rgba_unmultiplied(255, 255, 255, 170),
        );
    }
    painter.text(
        title_pos,
        egui::Align2::LEFT_TOP,
        "YTM-3DS Companion",
        FontId::proportional(FONT_SIZE_TITLE),
        title_color,
    );
    painter.text(
        Pos2::new(text_x, rect.min.y + 44.0),
        egui::Align2::LEFT_TOP,
        "Stream Proxy · Connect 3DS · Offline SD Sync & Player",
        FontId::proportional(12.5),
        sub_color,
    );

    // Right-aligned live Theme toggle button
    let btn_label = if is_vista {
        "Theme: Win Vista"
    } else {
        "Theme: Metro"
    };
    let btn_rect = Rect::from_min_size(
        Pos2::new(rect.max.x - 154.0, rect.center().y - 16.0),
        Vec2::new(140.0, 32.0),
    );
    let mut toggle_clicked = false;
    ui.allocate_new_ui(egui::UiBuilder::new().max_rect(btn_rect), |ui| {
        let btn = egui::Button::new(
            egui::RichText::new(btn_label)
                .color(if is_vista {
                    Color32::from_rgb(10, 34, 58)
                } else {
                    Color32::WHITE
                })
                .strong(),
        )
        .fill(if is_vista {
            Color32::from_rgba_unmultiplied(238, 247, 255, 225)
        } else {
            Color32::from_rgb(44, 44, 44)
        })
        .stroke(Stroke::new(
            1.0_f32,
            if is_vista {
                Color32::from_rgb(190, 222, 248)
            } else {
                p.primary
            },
        ))
        .rounding(if is_vista {
            Rounding::same(6.0)
        } else {
            Rounding::same(2.0)
        });
        if ui.add_sized(btn_rect.size(), btn).clicked() {
            toggle_clicked = true;
        }
    });

    toggle_clicked
}

/// Resolve the `assets/` directory on disk (used for tests / external tools).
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
        assert!(!palette_for("win_vista").is_dark);
        assert!(palette_for("metro").is_dark);
    }

    #[test]
    fn assets_and_embedded_icon_present() {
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
        let icon = load_window_icon().expect("embedded app_icon.png should decode");
        assert_eq!(icon.width, 48);
        assert_eq!(icon.height, 48);
    }
}

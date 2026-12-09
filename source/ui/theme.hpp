#pragma once

#include <citro2d.h>
#include <cstdint>

namespace ytm {

// Win Vista (Windows glass + Windows Mobile 6 QVGA) & Metro (WP7 2010)
// design tokens tailored for Nintendo 3DS / 2DS LCDs (400x240 top, 320x240 bottom)
// using the native Nintendo 3DS System Font (Rodin) and hardware glyphs.
namespace theme {

// Core Metro surface palette (pure black canvas for Metro mode)
constexpr u32 COLOR_BG           = C2D_Color32(0x00, 0x00, 0x00, 0xFF);
constexpr u32 COLOR_SURFACE      = C2D_Color32(0x11, 0x11, 0x11, 0xFF);
constexpr u32 COLOR_SURFACE_HI   = C2D_Color32(0x1E, 0x1E, 0x1E, 0xFF);
constexpr u32 COLOR_DIVIDER      = C2D_Color32(0x2A, 0x2A, 0x2A, 0xFF);
constexpr u32 COLOR_TRACK_BG     = C2D_Color32(0x28, 0x28, 0x28, 0xFF);

// Metro Typography colors (high contrast on pure black)
constexpr u32 COLOR_TEXT_PRIMARY = C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF);
constexpr u32 COLOR_TEXT_SECOND  = C2D_Color32(0xD4, 0xD4, 0xD4, 0xFF);
constexpr u32 COLOR_TEXT_MUTED   = C2D_Color32(0xA4, 0xA4, 0xA4, 0xFF);
constexpr u32 COLOR_TEXT_DIM     = C2D_Color32(0x88, 0x88, 0x88, 0xFF);

// Win Vista Typography & Accent tokens (high contrast on 240p LCD)
constexpr u32 AERO_TEXT_PRIMARY  = C2D_Color32(0x08, 0x18, 0x28, 0xFF); // Deep ink-navy on frosted white
constexpr u32 AERO_TEXT_SECOND   = C2D_Color32(0x10, 0x32, 0x52, 0xFF); // Dark azure-slate
constexpr u32 AERO_TEXT_MUTED    = C2D_Color32(0x2C, 0x46, 0x60, 0xFF); // High-contrast slate metadata
constexpr u32 AERO_TEXT_GLASS    = C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF); // Crisp white over glass chrome
constexpr u32 AERO_TEXT_SHADOW   = C2D_Color32(0x00, 0x0C, 0x1A, 0xF0); // Strong glass drop shadow
constexpr u32 AERO_ACCENT_BLUE   = C2D_Color32(0x06, 0x40, 0x7A, 0xFF); // Active playing track
constexpr u32 AERO_ACCENT_GREEN  = C2D_Color32(0x08, 0x74, 0x20, 0xFF); // Green ON state
constexpr u32 AERO_ROW_DIVIDER   = C2D_Color32(0x7D, 0xA2, 0xCE, 0x55); // Subtle row hairline
constexpr u32 AERO_FROST_BACKING = C2D_Color32(0xF4, 0xFA, 0xFF, 0xC4); // Balanced translucent Vista frost
constexpr u32 AERO_GLASS_RIM     = C2D_Color32(0xFF, 0xFF, 0xFF, 0xC8); // Luminous DWM glass inner top highlight
constexpr u32 AERO_GLASS_BORDER  = C2D_Color32(0x52, 0x8A, 0xBF, 0xAA); // Crisp Vista glass bevel border

// Metro accent presets (default: YouTube Music Red)
constexpr u32 ACCENT_YTM_RED     = C2D_Color32(0xFF, 0x00, 0x33, 0xFF);
constexpr u32 ACCENT_WP_CYAN     = C2D_Color32(0x1B, 0xA1, 0xE2, 0xFF);
constexpr u32 ACCENT_WP_LIME     = C2D_Color32(0xA4, 0xC4, 0x00, 0xFF);
constexpr u32 ACCENT_WP_AMBER    = C2D_Color32(0xF0, 0xA3, 0x0A, 0xFF);
constexpr u32 ACCENT_WP_MAGENTA  = C2D_Color32(0xD8, 0x00, 0x73, 0xFF);
constexpr u32 ACCENT_WP_VIOLET   = C2D_Color32(0xAA, 0x00, 0xFF, 0xFF);

constexpr u32 COLOR_SUCCESS      = C2D_Color32(0x22, 0xC5, 0x5E, 0xFF);
constexpr u32 COLOR_WARNING      = C2D_Color32(0xF5, 0x9E, 0x0B, 0xFF);
constexpr u32 COLOR_ERROR        = C2D_Color32(0xC0, 0x39, 0x2B, 0xFF);

// Screen dimensions
constexpr float TOP_WIDTH        = 400.0f;
constexpr float TOP_HEIGHT       = 240.0f;
constexpr float BOT_WIDTH        = 320.0f;
constexpr float BOT_HEIGHT       = 240.0f;

// Nintendo 3DS System Font (Rodin) scale (sized for 240p physical LCD legibility)
constexpr float FONT_PIVOT       = 0.70f; // Metro pivot header
constexpr float FONT_TITLE_LG    = 0.62f; // Top screen Now Playing track title (~18.6px)
constexpr float FONT_LYRIC_NOW   = 0.54f; // Active synced lyric line (~16.2px)
constexpr float FONT_ROW_TITLE   = 0.50f; // Track list row title (~15px)
constexpr float FONT_SUBTITLE    = 0.45f; // Artist / album / secondary labels (~13.5px)
constexpr float FONT_CAPTION     = 0.42f; // Timestamps, status bar, badges (~12.6px)
constexpr float FONT_MICRO       = 0.38f; // Compact tab labels & micro badges (~11.4px)

// Shared & Metro layout metrics
constexpr float TOP_STATUS_H     = 24.0f;
constexpr float BOT_PIVOT_H      = 32.0f;
constexpr float BOT_APPBAR_H     = 44.0f;
constexpr float ROW_HEIGHT       = 38.0f;
constexpr int   VISIBLE_ROWS     = 4;

// Win Vista QVGA layout metrics (Windows Mobile 6 2007 touch targets)
constexpr float AERO_TAB_H       = 30.0f; // 6 glossy Aero tabs (51x24 px > 21px stylus target)
constexpr float AERO_LIST_TOP    = 38.0f; // Top of dual-line rows inside frosted pane
constexpr float AERO_LIST_SUB_Y  = 68.0f; // Top of rows below Search box or Playlist back bar
constexpr float AERO_ROW_H       = 36.0f; // Generous 36px full-width dual-line row (4 rows = 144px)
constexpr int   AERO_VIS_ROWS    = 4;
constexpr int   AERO_SUB_ROWS    = 3;

// Authentic Nintendo 3DS System Font button glyphs (Private Use Area)
constexpr const char* GLYPH_A     = "\xEE\x80\x80"; // U+E000
constexpr const char* GLYPH_B     = "\xEE\x80\x81"; // U+E001
constexpr const char* GLYPH_X     = "\xEE\x80\x82"; // U+E002
constexpr const char* GLYPH_Y     = "\xEE\x80\x83"; // U+E003
constexpr const char* GLYPH_L     = "\xEE\x80\x84"; // U+E004
constexpr const char* GLYPH_R     = "\xEE\x80\x85"; // U+E005
constexpr const char* GLYPH_DPAD  = "\xEE\x80\x86"; // U+E006

} // namespace theme
} // namespace ytm

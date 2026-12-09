#pragma once

#include <citro2d.h>
#include <cstdint>

namespace ytm {

// Windows Phone 7 / Metro (2010) design tokens tailored for Nintendo 3DS LCDs
// (400x240 top screen, 320x240 bottom touchscreen) using the native 3DS System Font (Rodin).
namespace theme {

// Core Metro surface palette (pure black canvas for maximum LCD contrast & low power)
constexpr u32 COLOR_BG           = C2D_Color32(0x00, 0x00, 0x00, 0xFF);
constexpr u32 COLOR_SURFACE      = C2D_Color32(0x11, 0x11, 0x11, 0xFF);
constexpr u32 COLOR_SURFACE_HI   = C2D_Color32(0x1E, 0x1E, 0x1E, 0xFF);
constexpr u32 COLOR_DIVIDER      = C2D_Color32(0x2A, 0x2A, 0x2A, 0xFF);
constexpr u32 COLOR_TRACK_BG     = C2D_Color32(0x28, 0x28, 0x28, 0xFF);

// Typography colors
constexpr u32 COLOR_TEXT_PRIMARY = C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF);
constexpr u32 COLOR_TEXT_SECOND  = C2D_Color32(0xB8, 0xB8, 0xB8, 0xFF);
constexpr u32 COLOR_TEXT_MUTED   = C2D_Color32(0x6E, 0x6E, 0x6E, 0xFF);
constexpr u32 COLOR_TEXT_DIM     = C2D_Color32(0x4A, 0x4A, 0x4A, 0xFF);

// Metro accent presets (default: YouTube Music Red)
constexpr u32 ACCENT_YTM_RED     = C2D_Color32(0xFF, 0x00, 0x33, 0xFF);
constexpr u32 ACCENT_WP_CYAN     = C2D_Color32(0x1B, 0xA1, 0xE2, 0xFF);
constexpr u32 ACCENT_WP_LIME     = C2D_Color32(0xA4, 0xC4, 0x00, 0xFF);
constexpr u32 ACCENT_WP_AMBER    = C2D_Color32(0xF0, 0xA3, 0x0A, 0xFF);
constexpr u32 ACCENT_WP_MAGENTA  = C2D_Color32(0xD8, 0x00, 0x73, 0xFF);
constexpr u32 ACCENT_WP_VIOLET   = C2D_Color32(0xAA, 0x00, 0xFF, 0xFF);

constexpr u32 COLOR_SUCCESS      = C2D_Color32(0x22, 0xC5, 0x5E, 0xFF);
constexpr u32 COLOR_WARNING      = C2D_Color32(0xF5, 0x9E, 0x0B, 0xFF);

// Screen dimensions
constexpr float TOP_WIDTH        = 400.0f;
constexpr float TOP_HEIGHT       = 240.0f;
constexpr float BOT_WIDTH        = 320.0f;
constexpr float BOT_HEIGHT       = 240.0f;

// Nintendo 3DS System Font (Rodin) Metro type scale
constexpr float FONT_PIVOT       = 0.68f; // Bold lowercase Metro pivot headers
constexpr float FONT_TITLE_LG    = 0.66f; // Top screen Now Playing track title
constexpr float FONT_LYRIC_NOW   = 0.56f; // Active synced lyric line
constexpr float FONT_ROW_TITLE   = 0.48f; // Track list row title
constexpr float FONT_SUBTITLE    = 0.42f; // Artist / album / secondary labels
constexpr float FONT_CAPTION     = 0.36f; // Timestamps, status bar, badges

// Layout metrics
constexpr float TOP_STATUS_H     = 22.0f;
constexpr float BOT_PIVOT_H      = 32.0f;
constexpr float BOT_APPBAR_H     = 44.0f;
constexpr float ROW_HEIGHT       = 38.0f;
constexpr int   VISIBLE_ROWS     = 4;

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

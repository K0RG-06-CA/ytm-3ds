#include "ui/renderer.hpp"
#include "ui/theme.hpp"
#include "icons.h"
#include "aero.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>

namespace ytm {

using namespace theme;

namespace {

u32 hashTileColor(const std::string& seed) {
    static constexpr u32 kPalette[] = {
        C2D_Color32(0xB9, 0x1C, 0x1C, 0xFF),
        C2D_Color32(0x1D, 0x4E, 0xD8, 0xFF),
        C2D_Color32(0x0F, 0x76, 0x6E, 0xFF),
        C2D_Color32(0x7E, 0x22, 0xCE, 0xFF),
        C2D_Color32(0xB4, 0x53, 0x09, 0xFF),
        C2D_Color32(0xBE, 0x18, 0x5D, 0xFF)
    };
    size_t h = 5381;
    for (unsigned char c : seed) h = ((h << 5) + h) + c;
    return kPalette[h % 6];
}

std::string buildMonogram(const std::string& title) {
    std::string out;
    bool takeNext = true;
    for (char c : title) {
        if (c == ' ' || c == '-' || c == '_') {
            takeNext = true;
        } else if (takeNext && ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) {
            char up = (c >= 'a' && c <= 'z') ? static_cast<char>(c - 32) : c;
            out.push_back(up);
            takeNext = false;
            if (out.size() >= 3) break;
        }
    }
    return out.empty() ? "YTM" : out;
}

const char* formatBadge(const Track& tr) {
    if (tr.source == TrackSource::LocalSD) {
        switch (tr.format) {
            case AudioFormat::Mp3:  return "SD • MP3";
            case AudioFormat::Opus: return "SD • OPUS";
            case AudioFormat::Wav:  return "SD • WAV";
            default:                return "SD";
        }
    }
    return tr.cached ? "YTM • CACHED" : "YTM • STREAM";
}

} // namespace

u32 Renderer::accentColorForIndex(int idx) {
    static constexpr u32 kAccents[6] = {
        ACCENT_YTM_RED,
        ACCENT_WP_CYAN,
        ACCENT_WP_LIME,
        ACCENT_WP_AMBER,
        ACCENT_WP_MAGENTA,
        ACCENT_WP_VIOLET
    };
    return kAccents[(idx % 6 + 6) % 6];
}

const char* Renderer::accentNameForIndex(int idx) {
    static constexpr const char* kNames[6] = {
        "YTM Red", "WP Cyan", "Metro Lime", "Amber", "Magenta", "Violet"
    };
    return kNames[(idx % 6 + 6) % 6];
}

Renderer::Renderer() = default;

Renderer::~Renderer() {
    shutdown();
}

bool Renderer::init() {
    if (m_initialized) return true;

    if (!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE)) return false;
    if (!C2D_Init(C2D_DEFAULT_MAX_OBJECTS)) {
        C3D_Fini();
        return false;
    }
    C2D_Prepare();

    m_topTarget = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    m_botTarget = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);
    m_textBuf = C2D_TextBufNew(4096);
    if (!m_topTarget || !m_botTarget || !m_textBuf) {
        if (m_textBuf) { C2D_TextBufDelete(m_textBuf); m_textBuf = nullptr; }
        m_topTarget = nullptr;
        m_botTarget = nullptr;
        C2D_Fini();
        C3D_Fini();
        return false;
    }

    // Load the authentic Nintendo 3DS System Font (Rodin / CBFNT) and sprite sheets
    m_systemFont = C2D_FontLoadSystem(CFG_REGION_USA);
    m_iconSheet  = C2D_SpriteSheetLoad("romfs:/gfx/icons.t3x");
    m_aeroSheet  = C2D_SpriteSheetLoad("romfs:/gfx/aero.t3x");

    m_initialized = true;
    return true;
}

void Renderer::shutdown() {
    if (!m_initialized) return;
    if (m_aeroSheet) {
        C2D_SpriteSheetFree(m_aeroSheet);
        m_aeroSheet = nullptr;
    }
    if (m_iconSheet) {
        C2D_SpriteSheetFree(m_iconSheet);
        m_iconSheet = nullptr;
    }
    if (m_textBuf) {
        C2D_TextBufDelete(m_textBuf);
        m_textBuf = nullptr;
    }
    if (m_systemFont) {
        C2D_FontFree(m_systemFont);
        m_systemFont = nullptr;
    }
    m_topTarget = nullptr;
    m_botTarget = nullptr;
    C2D_Fini();
    C3D_Fini();
    m_initialized = false;
}

void Renderer::drawText(float x, float y, float scale, u32 color, const std::string& text) {
    if (text.empty() || !m_textBuf) return;
    C2D_Text t;
    if (m_systemFont) {
        C2D_TextFontParse(&t, m_systemFont, m_textBuf, text.c_str());
    } else {
        C2D_TextParse(&t, m_textBuf, text.c_str());
    }
    C2D_TextOptimize(&t);
    C2D_DrawText(&t, C2D_WithColor, x, y, 0.5f, scale, scale, color);
}

void Renderer::drawTextRight(float rightX, float y, float scale, u32 color, const std::string& text) {
    if (text.empty() || !m_textBuf) return;
    C2D_Text t;
    if (m_systemFont) {
        C2D_TextFontParse(&t, m_systemFont, m_textBuf, text.c_str());
    } else {
        C2D_TextParse(&t, m_textBuf, text.c_str());
    }
    C2D_TextOptimize(&t);
    float w = 0.0f, h = 0.0f;
    C2D_TextGetDimensions(&t, scale, scale, &w, &h);
    C2D_DrawText(&t, C2D_WithColor, rightX - w, y, 0.5f, scale, scale, color);
}

void Renderer::drawTextCentered(float centerX, float y, float scale, u32 color, const std::string& text) {
    if (text.empty() || !m_textBuf) return;
    C2D_Text t;
    if (m_systemFont) {
        C2D_TextFontParse(&t, m_systemFont, m_textBuf, text.c_str());
    } else {
        C2D_TextParse(&t, m_textBuf, text.c_str());
    }
    C2D_TextOptimize(&t);
    float w = 0.0f, h = 0.0f;
    C2D_TextGetDimensions(&t, scale, scale, &w, &h);
    C2D_DrawText(&t, C2D_WithColor, centerX - w * 0.5f, y, 0.5f, scale, scale, color);
}

void Renderer::drawCircleOutline(float cx, float cy, float r, float thickness, u32 color, u32 fillColor) {
    C2D_DrawCircleSolid(cx, cy, 0.4f, r, color);
    if (r > thickness) {
        C2D_DrawCircleSolid(cx, cy, 0.45f, r - thickness, fillColor);
    }
}

void Renderer::drawIconCentered(size_t iconIdx, float cx, float cy, float size) {
    if (!m_iconSheet || iconIdx >= C2D_SpriteSheetCount(m_iconSheet)) return;
    C2D_Image img = C2D_SpriteSheetGetImage(m_iconSheet, iconIdx);
    if (!img.tex || !img.subtex || img.subtex->width == 0 || img.subtex->height == 0) return;
    float sx = size / static_cast<float>(img.subtex->width);
    float sy = size / static_cast<float>(img.subtex->height);
    C2D_DrawImageAt(img, cx - size * 0.5f, cy - size * 0.5f, 0.55f, nullptr, sx, sy);
}

void Renderer::drawAeroSprite(size_t idx, float x, float y, float z, float w, float h) {
    if (!m_aeroSheet || idx >= C2D_SpriteSheetCount(m_aeroSheet)) return;
    C2D_Image img = C2D_SpriteSheetGetImage(m_aeroSheet, idx);
    if (!img.tex || !img.subtex || img.subtex->width == 0 || img.subtex->height == 0) return;
    float sx = w / static_cast<float>(img.subtex->width);
    float sy = h / static_cast<float>(img.subtex->height);
    C2D_DrawImageAt(img, x, y, z, nullptr, sx, sy);
}

void Renderer::drawAeroSpriteCentered(size_t idx, float cx, float cy, float z, float size) {
    drawAeroSprite(idx, cx - size * 0.5f, cy - size * 0.5f, z, size, size);
}

void Renderer::drawAeroGlassPanel(float x, float y, float z, float w, float h) {
    // Classic Windows 7 Aero Glass: outer dark hairline + inner white specular rim + 50% split gloss
    u32 outerBorder = C2D_Color32(0x07, 0x38, 0x60, 0x90);
    u32 innerRim    = C2D_Color32(0xFF, 0xFF, 0xFF, 0xC8);
    u32 upperGlass  = C2D_Color32(0xF0, 0xFA, 0xFF, 0xB8);
    u32 lowerGlass  = C2D_Color32(0xCA, 0xEC, 0xFF, 0x9C);

    C2D_DrawRectSolid(x, y, z, w, h, outerBorder);
    C2D_DrawRectSolid(x + 1.0f, y + 1.0f, z + 0.01f, w - 2.0f, h - 2.0f, innerRim);
    float halfH = (h - 4.0f) * 0.48f;
    C2D_DrawRectSolid(x + 2.0f, y + 2.0f, z + 0.02f, w - 4.0f, halfH, upperGlass);
    C2D_DrawRectSolid(x + 2.0f, y + 2.0f + halfH, z + 0.02f, w - 4.0f, (h - 4.0f) - halfH, lowerGlass);
}

void Renderer::drawAeroPane(float x, float y, float z, float w, float h) {
    // Crisp frosted-white Windows 7 Explorer content surface
    C2D_DrawRectSolid(x, y, z, w, h, C2D_Color32(0x2C, 0x62, 0x8B, 0xB0));
    C2D_DrawRectSolid(x + 1.0f, y + 1.0f, z + 0.01f, w - 2.0f, h - 2.0f, C2D_Color32(0xF4, 0xFA, 0xFF, 0xEC));
}

void Renderer::drawAeroRowSelected(float x, float y, float z, float w, float h) {
    // Windows 7 Aero ice-blue selection highlight with #7da2ce border
    C2D_DrawRectSolid(x, y, z, w, h, C2D_Color32(0x7D, 0xA2, 0xCE, 0xFF));
    float halfH = (h - 2.0f) * 0.5f;
    C2D_DrawRectSolid(x + 1.0f, y + 1.0f, z + 0.01f, w - 2.0f, halfH, C2D_Color32(0xE8, 0xF6, 0xFF, 0xFF));
    C2D_DrawRectSolid(x + 1.0f, y + 1.0f + halfH, z + 0.01f, w - 2.0f, (h - 2.0f) - halfH, C2D_Color32(0xBE, 0xE2, 0xFF, 0xFF));
}

std::string Renderer::truncate(const std::string& s, size_t maxChars) {
    // UTF-8 codepoint-aware truncation (never splits multi-byte sequences mid-character)
    size_t codepoints = 0;
    size_t cutByte = s.size();
    size_t target = (maxChars > 2) ? (maxChars - 2) : maxChars;
    bool cutRecorded = false;

    for (size_t i = 0; i < s.size(); ++i) {
        if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) {
            if (codepoints == target && !cutRecorded) {
                cutByte = i;
                cutRecorded = true;
            }
            ++codepoints;
            if (codepoints > maxChars) {
                return (maxChars > 2) ? (s.substr(0, cutByte) + "..") : s.substr(0, cutByte);
            }
        }
    }
    return s;
}

std::string Renderer::formatTime(double sec) {
    if (!std::isfinite(sec) || sec < 0.0) sec = 0.0;
    if (sec > 359999.0) sec = 359999.0; // Cap at 5999:59
    int total = static_cast<int>(sec);
    int m = total / 60;
    int s = total % 60;
    char buf[16];
    snprintf(buf, sizeof(buf), "%d:%02d", m, s);
    return buf;
}

void Renderer::render(const RenderState& state) {
    if (!m_initialized) return;

    u32 accent = accentColorForIndex(state.settings.accentIndex);
    C2D_TextBufClear(m_textBuf);

    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);

    // Top Screen (400 x 240)
    C2D_TargetClear(m_topTarget, COLOR_BG);
    C2D_SceneBegin(m_topTarget);
    renderTopScreen(state, accent);

    // Bottom Screen (320 x 240)
    C2D_TargetClear(m_botTarget, COLOR_BG);
    C2D_SceneBegin(m_botTarget);
    renderBottomScreen(state, accent);

    C3D_FrameEnd(0);
}

void Renderer::renderTopScreen(const RenderState& state, u32 accent) {
    bool aero = (state.settings.uiTheme == UiTheme::FrutigerAero);
    u32 txtPrimary = aero ? C2D_Color32(0x06, 0x28, 0x42, 0xFF) : COLOR_TEXT_PRIMARY;
    u32 txtSecond  = aero ? C2D_Color32(0x0E, 0x42, 0x69, 0xFF) : COLOR_TEXT_SECOND;
    u32 txtMuted   = aero ? C2D_Color32(0x1E, 0x56, 0x7D, 0xFF) : COLOR_TEXT_MUTED;
    u32 barAccent  = aero ? C2D_Color32(0x22, 0xC5, 0x5E, 0xFF) : accent;

    if (aero) {
        // Real POV-Ray 3.7 raytraced Frutiger Aero aurora & refractive glass-bubble backdrop
        drawAeroSprite(aero_bg_top_idx, 0.0f, 0.0f, 0.1f, TOP_WIDTH, TOP_HEIGHT);
        drawAeroGlassPanel(8.0f, 4.0f, 0.2f, TOP_WIDTH - 16.0f, 20.0f);
        drawAeroGlassPanel(8.0f, 30.0f, 0.2f, TOP_WIDTH - 16.0f, 154.0f);
        drawAeroGlassPanel(8.0f, 192.0f, 0.2f, TOP_WIDTH - 16.0f, 42.0f);
    }

    // 1. Status Bar
    drawText(14.0f, 7.0f, FONT_CAPTION, aero ? txtPrimary : accent, aero ? "YTM-3DS Aero" : "YTM-3DS");

    time_t now = time(nullptr);
    struct tm ltBuf{};
    char clockBuf[16] = "00:00";
    if (localtime_r(&now, &ltBuf)) {
        snprintf(clockBuf, sizeof(clockBuf), "%02d:%02d", ltBuf.tm_hour, ltBuf.tm_min);
    }

    int batPct = std::min(100, std::max(0, state.batteryPercent));
    char statusRight[80];
    snprintf(statusRight, sizeof(statusRight), "%s%s  %s  %d%%%s  %s",
             state.signedIn ? "ACCT  " : "",
             state.settings.pocketModeEnabled ? "POCKET" : "",
             state.settings.offlineOnly ? "SD-ONLY" : (state.wifiConnected ? "WI-FI" : "NO NET"),
             batPct,
             state.charging ? "+" : "",
             clockBuf);
    drawTextRight(TOP_WIDTH - 14.0f, 7.0f, FONT_CAPTION, txtMuted, statusRight);

    // 2. Main Content Area
    if (!state.hasTrack || !state.currentTrack) {
        C2D_DrawRectSolid(16.0f, 52.0f, 0.3f, 4.0f, 108.0f, barAccent);
        drawText(28.0f, 50.0f, FONT_TITLE_LG, txtPrimary, "ready to play");
        drawText(28.0f, 82.0f, FONT_SUBTITLE, txtSecond, "Drop MP3 / Opus / WAV files in:");
        drawText(28.0f, 102.0f, FONT_SUBTITLE, aero ? C2D_Color32(0x02, 0x64, 0x99, 0xFF) : accent,
                 "sdmc:/3ds/ytm-3ds/music/");
        drawText(28.0f, 126.0f, FONT_SUBTITLE, txtMuted, "Or open Search / Library to stream YouTube Music.");
        drawText(28.0f, 148.0f, FONT_CAPTION, txtMuted,
                 "Close your 2DS XL lid anytime while playing for pocket MP3 mode.");
    } else if (state.showLyrics) {
        drawText(16.0f, 36.0f, FONT_CAPTION, txtMuted,
                 "LYRICS  —  " + truncate(state.currentTrack->title, 36));

        if (!state.currentLyrics || state.currentLyrics->empty()) {
            C2D_DrawRectSolid(16.0f, 92.0f, 0.3f, 3.0f, 46.0f, barAccent);
            drawText(28.0f, 94.0f, FONT_ROW_TITLE, txtSecond, "No synced lyrics found");
            drawText(28.0f, 118.0f, FONT_CAPTION, txtMuted,
                     "Place a matching .lrc file on SD or connect to Wi-Fi for LRCLib.");
        } else {
            const auto& lyrics = *state.currentLyrics;
            int activeIdx = 0;
            for (size_t i = 0; i < lyrics.size(); ++i) {
                if (lyrics[i].timeSec <= state.elapsedSec + 0.15) {
                    activeIdx = static_cast<int>(i);
                } else {
                    break;
                }
            }

            float yPositions[4] = {56.0f, 84.0f, 120.0f, 148.0f};
            int startLine = activeIdx - 1;
            for (int slot = 0; slot < 4; ++slot) {
                int idx = startLine + slot;
                if (idx < 0 || idx >= static_cast<int>(lyrics.size())) continue;
                bool isCurrent = (idx == activeIdx);
                if (isCurrent) {
                    if (aero) {
                        C2D_DrawRectSolid(16.0f, yPositions[slot] - 2.0f, 0.3f, TOP_WIDTH - 32.0f, 26.0f,
                                          C2D_Color32(0xFF, 0xFF, 0xFF, 0xC8));
                    }
                    C2D_DrawRectSolid(16.0f, yPositions[slot] + 1.0f, 0.35f, 3.0f, 20.0f, barAccent);
                    drawText(26.0f, yPositions[slot], FONT_LYRIC_NOW, txtPrimary,
                             truncate(lyrics[idx].text, 36));
                } else {
                    drawText(26.0f, yPositions[slot], FONT_SUBTITLE, txtMuted,
                             truncate(lyrics[idx].text, 44));
                }
            }
        }
    } else {
        const Track& tr = *state.currentTrack;

        // Album Art Tile (104 x 104) — real JPEG/ID3v2 texture or monogram fallback
        float tileX = 16.0f;
        float tileY = 46.0f;
        float tileS = 104.0f;
        if (aero) {
            // Classic Aero crisp white glass rim around album art
            C2D_DrawRectSolid(tileX - 2.0f, tileY - 2.0f, 0.3f, tileS + 4.0f, tileS + 4.0f,
                              C2D_Color32(0xFF, 0xFF, 0xFF, 0xE8));
        }
        bool drewArt = false;
        if (state.coverArt && state.coverArt->isLoaded()) {
            C2D_Image img = state.coverArt->image();
            if (img.tex && img.subtex && img.subtex->width > 0 && img.subtex->height > 0) {
                float sx = tileS / static_cast<float>(img.subtex->width);
                float sy = tileS / static_cast<float>(img.subtex->height);
                C2D_DrawImageAt(img, tileX, tileY, 0.35f, nullptr, sx, sy);
                C2D_DrawRectSolid(tileX, tileY + tileS - 3.0f, 0.4f, tileS, 3.0f, barAccent);
                drewArt = true;
            }
        }
        if (!drewArt) {
            u32 tileBg = aero ? C2D_Color32(0x02, 0x84, 0xC7, 0xFF) : hashTileColor(tr.title + tr.artist);
            C2D_DrawRectSolid(tileX, tileY, 0.32f, tileS, tileS, tileBg);
            if (aero) {
                // Upper Aero gloss sheen on fallback tile
                C2D_DrawRectSolid(tileX, tileY, 0.34f, tileS, tileS * 0.45f, C2D_Color32(0xFF, 0xFF, 0xFF, 0x45));
            }
            C2D_DrawRectSolid(tileX, tileY + tileS - 6.0f, 0.36f, tileS, 6.0f, barAccent);
            drawText(tileX + 10.0f, tileY + tileS - 36.0f, 0.78f, C2D_Color32(0xFF, 0xFF, 0xFF, 0xF0),
                     buildMonogram(tr.title));
        }

        // Right-side Track Metadata + Shuffle / Repeat Badges
        float metaX = 134.0f;
        std::string npHeader = "NOW PLAYING";
        if (state.settings.shuffle) npHeader += "  •  SHUF";
        if (state.settings.repeat == RepeatMode::One) npHeader += "  •  REP 1";
        else if (state.settings.repeat == RepeatMode::All) npHeader += "  •  REP";
        drawText(metaX, 44.0f, FONT_CAPTION, txtMuted, npHeader);
        drawText(metaX, 60.0f, FONT_TITLE_LG, txtPrimary, truncate(tr.title, 22));
        drawText(metaX, 88.0f, FONT_ROW_TITLE, txtSecond, truncate(tr.artist, 28));
        drawText(metaX, 108.0f, FONT_CAPTION, txtMuted, truncate(tr.album, 32));

        // Live 7-Band Equalizer + Format Badge
        float visX = metaX;
        float visBaseY = 148.0f;
        for (int b = 0; b < AudioPlayer::kVisBands; ++b) {
            float rawLvl = (state.playing && !state.paused) ? state.visLevels[b] : 0.12f;
            float lvl = std::isfinite(rawLvl) ? std::min(1.0f, std::max(0.0f, rawLvl)) : 0.12f;
            float h = std::max(3.0f, lvl * 20.0f);
            C2D_DrawRectSolid(visX + b * 7.0f, visBaseY - h, 0.35f, 4.0f, h, barAccent);
        }
        drawText(visX + AudioPlayer::kVisBands * 7.0f + 10.0f, visBaseY - 13.0f, FONT_CAPTION,
                 txtMuted, formatBadge(tr));
    }

    // 3. Status toast (if downloading/searching)
    if (!state.statusBanner.empty()) {
        C2D_DrawRectSolid(14.0f, 162.0f, 0.42f, TOP_WIDTH - 28.0f, 20.0f,
                          aero ? C2D_Color32(0xFF, 0xFF, 0xFF, 0xDC) : COLOR_SURFACE_HI);
        C2D_DrawRectSolid(14.0f, 162.0f, 0.45f, 3.0f, 20.0f, barAccent);
        drawText(22.0f, 165.0f, FONT_CAPTION, txtPrimary, truncate(state.statusBanner, 50));
    }

    // 4. Bottom Progress Bar & Nintendo Glyph Hints
    double trackDur = state.currentTrack ? state.currentTrack->durationSec : 0.0;
    double dur = (std::isfinite(state.durationSec) && state.durationSec > 0.0) ? state.durationSec : trackDur;
    float pct = 0.0f;
    if (std::isfinite(dur) && dur > 0.0 && std::isfinite(state.elapsedSec)) {
        pct = static_cast<float>(std::min(1.0, std::max(0.0, state.elapsedSec / dur)));
    }

    float barX = 16.0f;
    float barY = aero ? 200.0f : 204.0f;
    float barW = TOP_WIDTH - 32.0f;
    float barH = aero ? 6.0f : 3.0f;
    C2D_DrawRectSolid(barX, barY, 0.3f, barW, barH,
                      aero ? C2D_Color32(0x0B, 0x42, 0x6B, 0x80) : COLOR_TRACK_BG);
    if (pct > 0.0f) {
        C2D_DrawRectSolid(barX, barY, 0.35f, barW * pct, barH, barAccent);
        if (aero) {
            // Classic Windows 7 glossy top highlight stripe on progress bar
            C2D_DrawRectSolid(barX, barY, 0.38f, barW * pct, barH * 0.45f,
                              C2D_Color32(0xFF, 0xFF, 0xFF, 0x70));
        }
    }

    drawText(barX, 212.0f, FONT_CAPTION, txtSecond, formatTime(state.elapsedSec));

    std::string hint = std::string(GLYPH_Y) + (state.showLyrics ? " art   " : " lyrics   ") +
                       GLYPH_L + "/" + GLYPH_R + " skip   SEL screen";
    drawTextCentered(TOP_WIDTH * 0.5f, 212.0f, FONT_CAPTION, txtMuted, hint);

    drawTextRight(TOP_WIDTH - 16.0f, 212.0f, FONT_CAPTION, txtSecond, formatTime(dur));
}

void Renderer::renderBottomScreen(const RenderState& state, u32 accent) {
    bool aero = (state.settings.uiTheme == UiTheme::FrutigerAero);
    u32 txtPrimary = aero ? C2D_Color32(0x06, 0x28, 0x42, 0xFF) : COLOR_TEXT_PRIMARY;
    u32 txtSecond  = aero ? C2D_Color32(0x0E, 0x42, 0x69, 0xFF) : COLOR_TEXT_SECOND;
    u32 txtMuted   = aero ? C2D_Color32(0x2A, 0x5A, 0x7A, 0xFF) : COLOR_TEXT_MUTED;
    u32 txtDim     = aero ? C2D_Color32(0x42, 0x6E, 0x8C, 0xFF) : COLOR_TEXT_DIM;
    u32 hiAccent   = aero ? C2D_Color32(0x02, 0x77, 0xBD, 0xFF) : accent;

    if (aero) {
        // Real POV-Ray 3.7 raytraced Frutiger Aero bottom backdrop + frosted Explorer content pane
        drawAeroSprite(aero_bg_bot_idx, 0.0f, 0.0f, 0.1f, BOT_WIDTH, BOT_HEIGHT);
        drawAeroPane(6.0f, BOT_PIVOT_H + 2.0f, 0.18f, BOT_WIDTH - 12.0f,
                     BOT_HEIGHT - BOT_PIVOT_H - BOT_APPBAR_H - 6.0f);
    }

    // 1. Sliding Pivot / Aero Tab Header
    static constexpr const char* kTabLabels[6] = {"queue", "home", "library", "sd card", "search", "settings"};
    int activeIdx = static_cast<int>(state.activeTab);
    float cursorX = 8.0f;
    for (int offset = 0; offset < 5; ++offset) {
        int idx = ((activeIdx + offset) % 6 + 6) % 6;
        bool isActive = (offset == 0);
        float tabW = isActive ? 68.0f : 58.0f;
        if (aero) {
            if (isActive) {
                drawAeroRowSelected(cursorX, 4.0f, 0.25f, tabW, 24.0f);
                drawTextCentered(cursorX + tabW * 0.5f, 9.0f, 0.48f, txtPrimary, kTabLabels[idx]);
            } else {
                drawAeroGlassPanel(cursorX, 5.0f, 0.22f, tabW, 22.0f);
                drawTextCentered(cursorX + tabW * 0.5f, 9.5f, 0.44f, txtSecond, kTabLabels[idx]);
            }
            cursorX += tabW + 4.0f;
        } else {
            float scale = isActive ? 0.58f : 0.48f;
            drawText(cursorX, isActive ? 5.0f : 8.0f, scale,
                     isActive ? COLOR_TEXT_PRIMARY : COLOR_TEXT_DIM, kTabLabels[idx]);
            if (isActive) {
                C2D_DrawRectSolid(cursorX, BOT_PIVOT_H - 2.0f, 0.35f, 48.0f, 2.0f, accent);
            }
            cursorX += (isActive ? 74.0f : 62.0f);
        }
        if (cursorX > BOT_WIDTH - 10.0f) break;
    }
    if (!aero) {
        C2D_DrawRectSolid(0.0f, BOT_PIVOT_H, 0.3f, BOT_WIDTH, 1.0f, COLOR_DIVIDER);
    }

    // 2. Content Body (y: 34 .. 195)
    float bodyY = BOT_PIVOT_H + 4.0f;
    int safeScroll = std::max(0, state.scrollOffset);

    auto drawRowBg = [&](float ry, bool sel, bool isNow) {
        if (aero) {
            if (sel) drawAeroRowSelected(8.0f, ry, 0.25f, BOT_WIDTH - 16.0f, ROW_HEIGHT - 2.0f);
            else if (isNow) C2D_DrawRectSolid(8.0f, ry, 0.24f, 3.0f, ROW_HEIGHT - 2.0f, hiAccent);
        } else {
            if (sel) {
                C2D_DrawRectSolid(0.0f, ry, 0.25f, BOT_WIDTH, ROW_HEIGHT - 2.0f, COLOR_SURFACE);
                C2D_DrawRectSolid(0.0f, ry, 0.35f, 3.0f, ROW_HEIGHT - 2.0f, accent);
            } else if (isNow) {
                C2D_DrawRectSolid(0.0f, ry, 0.35f, 3.0f, ROW_HEIGHT - 2.0f, COLOR_TEXT_MUTED);
            }
        }
    };

    if (state.activeTab == PivotTab::Settings) {
        struct SettingRow {
            const char* label;
            std::string value;
            bool on;
        };
        const char* repeatStr = (state.settings.repeat == RepeatMode::Off) ? "OFF"
                              : (state.settings.repeat == RepeatMode::All) ? "ALL" : "ONE";
        SettingRow rows[9] = {
            {"UI Theme", aero ? "AERO 2007" : "WP7 METRO", true},
            {"Google Account (cookies.txt)", state.signedIn ? "SIGNED IN" : "RELOAD", state.signedIn},
            {"Pocket Mode (Lid-Closed Play)", state.settings.pocketModeEnabled ? "ON" : "OFF", state.settings.pocketModeEnabled},
            {"Pocket L/R Track Skip", state.settings.pocketShoulderSkip ? "ON" : "OFF", state.settings.pocketShoulderSkip},
            {"Offline SD-Only Mode", state.settings.offlineOnly ? "ON" : "OFF", state.settings.offlineOnly},
            {"Shuffle Queue", state.settings.shuffle ? "ON" : "OFF", state.settings.shuffle},
            {"Repeat Mode", repeatStr, state.settings.repeat != RepeatMode::Off},
            {"Metro Accent Color", accentNameForIndex(state.settings.accentIndex), true},
            {"Clear SD Stream/Art Cache", state.cacheSizeLabel.empty() ? "CLEAR" : truncate(state.cacheSizeLabel, 10), false}
        };

        int maxVis = 4;
        for (int i = 0; i < maxVis; ++i) {
            int idx = safeScroll + i;
            if (idx < 0 || idx >= 9) break;
            float ry = bodyY + i * ROW_HEIGHT;
            bool sel = (idx == state.selectedIndex);
            drawRowBg(ry, sel, false);
            drawText(14.0f, ry + 10.0f, FONT_SUBTITLE, sel ? txtPrimary : txtSecond, rows[idx].label);

            float pillX = BOT_WIDTH - 78.0f;
            u32 pillCol = rows[idx].on
                ? (aero ? C2D_Color32(0x16, 0xA3, 0x4A, 0xFF) : accent)
                : (aero ? C2D_Color32(0x94, 0xA3, 0xB8, 0xFF) : COLOR_TRACK_BG);
            C2D_DrawRectSolid(pillX, ry + 9.0f, 0.3f, 64.0f, 18.0f, pillCol);
            if (aero && rows[idx].on) {
                C2D_DrawRectSolid(pillX, ry + 9.0f, 0.32f, 64.0f, 8.0f, C2D_Color32(0xFF, 0xFF, 0xFF, 0x48));
            }
            drawTextCentered(pillX + 32.0f, ry + 11.0f, FONT_CAPTION, COLOR_TEXT_PRIMARY, rows[idx].value);
        }
    } else if (state.activeTab == PivotTab::Library && !state.inPlaylistDetail) {
        if (!state.signedIn) {
            C2D_DrawRectSolid(12.0f, bodyY + 6.0f, 0.3f, 3.0f, 128.0f, hiAccent);
            drawText(22.0f, bodyY + 6.0f, FONT_ROW_TITLE, txtPrimary, "Sync Google Playlists");
            drawText(22.0f, bodyY + 28.0f, FONT_CAPTION, txtSecond, "1. Sign in to music.youtube.com on PC/phone");
            drawText(22.0f, bodyY + 46.0f, FONT_CAPTION, txtSecond, "2. Export cookies.txt (or Cookie header)");
            drawText(22.0f, bodyY + 64.0f, FONT_CAPTION, txtSecond, "3. Copy to:");
            drawText(22.0f, bodyY + 80.0f, FONT_CAPTION, hiAccent, "sdmc:/3ds/ytm-3ds/cookies.txt");
            drawText(22.0f, bodyY + 106.0f, FONT_SUBTITLE, txtPrimary,
                     std::string("Press ") + GLYPH_A + " to reload account");
        } else {
            const auto* playlists = state.visiblePlaylists;
            if (!playlists || playlists->empty()) {
                drawText(14.0f, bodyY + 24.0f, FONT_SUBTITLE, txtMuted,
                         std::string("Press ") + GLYPH_A + " to load your playlists");
            } else {
                for (int i = 0; i < VISIBLE_ROWS; ++i) {
                    int idx = safeScroll + i;
                    if (idx < 0 || idx >= static_cast<int>(playlists->size())) break;
                    const Playlist& pl = (*playlists)[idx];
                    float ry = bodyY + i * ROW_HEIGHT;
                    bool sel = (idx == state.selectedIndex);
                    drawRowBg(ry, sel, false);

                    drawText(14.0f, ry + 4.0f, FONT_ROW_TITLE, sel ? txtPrimary : txtSecond, truncate(pl.title, 25));
                    drawText(14.0f, ry + 21.0f, FONT_CAPTION, txtMuted,
                             truncate(pl.subtitle.empty() ? "Playlist" : pl.subtitle, 28));
                    drawTextRight(BOT_WIDTH - 12.0f, ry + 13.0f, FONT_CAPTION, txtDim,
                                  std::string(GLYPH_X) + " DL  >");
                }
            }
        }
    } else {
        float listStartY = bodyY;
        int maxRows = VISIBLE_ROWS;

        if (state.activeTab == PivotTab::Search) {
            C2D_DrawRectSolid(12.0f, bodyY + 2.0f, 0.3f, BOT_WIDTH - 24.0f, 24.0f,
                              aero ? C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF) : COLOR_SURFACE_HI);
            C2D_DrawRectSolid(12.0f, bodyY + 25.0f, 0.35f, BOT_WIDTH - 24.0f, 1.5f, hiAccent);
            std::string boxText = state.searchQuery.empty()
                ? (std::string("Tap here or ") + GLYPH_X + " to search YouTube Music")
                : ("Search: " + truncate(state.searchQuery, 26));
            drawText(18.0f, bodyY + 6.0f, FONT_SUBTITLE,
                     state.searchQuery.empty() ? txtMuted : txtPrimary, boxText);
            listStartY = bodyY + 30.0f;
            maxRows = 3;
        } else if (state.activeTab == PivotTab::Library && state.inPlaylistDetail) {
            C2D_DrawRectSolid(8.0f, bodyY, 0.3f, BOT_WIDTH - 16.0f, 24.0f,
                              aero ? C2D_Color32(0xDC, 0xF0, 0xFF, 0xFF) : COLOR_SURFACE_HI);
            C2D_DrawRectSolid(8.0f, bodyY, 0.35f, 3.0f, 24.0f, hiAccent);
            drawText(16.0f, bodyY + 4.0f, FONT_SUBTITLE, txtPrimary,
                     "< " + truncate(state.openPlaylistTitle, 22));
            drawTextRight(BOT_WIDTH - 14.0f, bodyY + 5.0f, FONT_CAPTION, txtMuted,
                          std::string(GLYPH_B) + " back");
            listStartY = bodyY + 28.0f;
            maxRows = 3;
        }

        const auto* tracks = state.visibleTracks;
        if (!tracks || tracks->empty()) {
            const char* emptyMsg = (state.activeTab == PivotTab::SdCard)
                ? "No local audio in /3ds/ytm-3ds/music/"
                : (state.activeTab == PivotTab::Search)
                    ? "Enter a song or artist to search"
                    : (state.activeTab == PivotTab::Home)
                        ? "Press A to load YouTube Music Feed"
                        : (state.activeTab == PivotTab::Library)
                            ? "Playlist is empty"
                            : "Queue is empty — pick a song!";
            drawText(14.0f, listStartY + 24.0f, FONT_SUBTITLE, txtMuted, emptyMsg);
        } else {
            for (int i = 0; i < maxRows; ++i) {
                int idx = safeScroll + i;
                if (idx < 0 || idx >= static_cast<int>(tracks->size())) break;
                const Track& item = (*tracks)[idx];
                float ry = listStartY + i * ROW_HEIGHT;
                bool sel = (idx == state.selectedIndex);
                bool isNow = state.hasTrack && state.currentTrack && (item.id == state.currentTrack->id);
                drawRowBg(ry, sel, isNow);

                drawText(14.0f, ry + 4.0f, FONT_ROW_TITLE,
                         isNow ? hiAccent : (sel ? txtPrimary : txtSecond),
                         truncate(item.title, 25));
                drawText(14.0f, ry + 21.0f, FONT_CAPTION, txtMuted,
                         truncate(item.artist, 28));

                std::string rightMeta = std::string(item.cached ? "SD " : "NET ") +
                                        (item.durationSec > 0.0 ? formatTime(item.durationSec) : "");
                drawTextRight(BOT_WIDTH - 12.0f, ry + 13.0f, FONT_CAPTION, txtDim, rightMeta);
            }
        }
    }

    // 3. Bottom Transport Bar (y: 196 .. 240)
    float barTop = BOT_HEIGHT - BOT_APPBAR_H;
    float cy = barTop + BOT_APPBAR_H * 0.5f;

    if (aero) {
        // Windows Media Player 11/12 Aero Glass bar + real POV-Ray/Inkscape raytraced glass orbs!
        drawAeroGlassPanel(6.0f, barTop + 2.0f, 0.25f, BOT_WIDTH - 12.0f, BOT_APPBAR_H - 5.0f);
        drawAeroSpriteCentered(aero_btn_prev_idx, 52.0f, cy, 0.55f, 34.0f);
        drawAeroSpriteCentered((state.playing && !state.paused) ? aero_btn_pause_idx : aero_btn_play_idx,
                               128.0f, cy, 0.55f, 38.0f);
        drawAeroSpriteCentered(aero_btn_next_idx, 204.0f, cy, 0.55f, 34.0f);
        drawAeroSpriteCentered(aero_btn_sleep_idx, 276.0f, cy, 0.55f, 34.0f);
    } else {
        C2D_DrawRectSolid(0.0f, barTop, 0.3f, BOT_WIDTH, 1.0f, COLOR_DIVIDER);
        C2D_DrawRectSolid(0.0f, barTop + 1.0f, 0.25f, BOT_WIDTH, BOT_APPBAR_H - 1.0f, COLOR_BG);

        drawCircleOutline(52.0f, cy, 15.0f, 1.6f, COLOR_TEXT_SECOND, COLOR_BG);
        drawIconCentered(icons_prev_idx, 52.0f, cy, 18.0f);

        C2D_DrawCircleSolid(128.0f, cy, 0.4f, 17.0f, accent);
        drawIconCentered((state.playing && !state.paused) ? icons_pause_idx : icons_play_idx,
                         128.0f, cy, 20.0f);

        drawCircleOutline(204.0f, cy, 15.0f, 1.6f, COLOR_TEXT_SECOND, COLOR_BG);
        drawIconCentered(icons_next_idx, 204.0f, cy, 18.0f);

        drawCircleOutline(276.0f, cy, 15.0f, 1.6f, COLOR_TEXT_MUTED, COLOR_SURFACE);
        drawIconCentered(icons_sleep_idx, 276.0f, cy, 18.0f);
    }
}

} // namespace ytm

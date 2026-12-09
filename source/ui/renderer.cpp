#include "ui/renderer.hpp"
#include "ui/theme.hpp"
#include "icons.h"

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

    // Load the authentic Nintendo 3DS System Font (Rodin / CBFNT)
    m_systemFont = C2D_FontLoadSystem(CFG_REGION_USA);
    m_iconSheet = C2D_SpriteSheetLoad("romfs:/gfx/icons.t3x");

    m_initialized = true;
    return true;
}

void Renderer::shutdown() {
    if (!m_initialized) return;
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
    // 1. Metro Status Bar
    drawText(14.0f, 6.0f, FONT_CAPTION, accent, "YTM-3DS");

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
    drawTextRight(TOP_WIDTH - 14.0f, 6.0f, FONT_CAPTION, COLOR_TEXT_MUTED, statusRight);

    // 2. Main Content Area
    if (!state.hasTrack || !state.currentTrack) {
        // Metro empty / welcome state
        C2D_DrawRectSolid(14.0f, 52.0f, 0.3f, 4.0f, 112.0f, accent);
        drawText(28.0f, 50.0f, FONT_TITLE_LG, COLOR_TEXT_PRIMARY, "ready to play");
        drawText(28.0f, 82.0f, FONT_SUBTITLE, COLOR_TEXT_SECOND, "Drop MP3 / Opus / WAV files in:");
        drawText(28.0f, 102.0f, FONT_SUBTITLE, accent, "sdmc:/3ds/ytm-3ds/music/");
        drawText(28.0f, 126.0f, FONT_SUBTITLE, COLOR_TEXT_MUTED, "Or open the Search tab to stream from YouTube Music.");
        drawText(28.0f, 148.0f, FONT_CAPTION, COLOR_TEXT_MUTED,
                 std::string("Close your 2DS XL lid anytime while playing for pocket MP3 mode."));
    } else if (state.showLyrics) {
        // Metro Synced Lyrics View
        drawText(14.0f, 28.0f, FONT_CAPTION, COLOR_TEXT_MUTED,
                 "LYRICS  —  " + truncate(state.currentTrack->title, 36));

        if (!state.currentLyrics || state.currentLyrics->empty()) {
            C2D_DrawRectSolid(14.0f, 92.0f, 0.3f, 3.0f, 46.0f, accent);
            drawText(26.0f, 94.0f, FONT_ROW_TITLE, COLOR_TEXT_SECOND, "No synced lyrics found");
            drawText(26.0f, 118.0f, FONT_CAPTION, COLOR_TEXT_MUTED,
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

            float yPositions[4] = {54.0f, 82.0f, 120.0f, 148.0f};
            int startLine = activeIdx - 1;
            for (int slot = 0; slot < 4; ++slot) {
                int idx = startLine + slot;
                if (idx < 0 || idx >= static_cast<int>(lyrics.size())) continue;
                bool isCurrent = (idx == activeIdx);
                if (isCurrent) {
                    C2D_DrawRectSolid(14.0f, yPositions[slot] + 2.0f, 0.3f, 3.0f, 22.0f, accent);
                    drawText(24.0f, yPositions[slot], FONT_LYRIC_NOW, COLOR_TEXT_PRIMARY,
                             truncate(lyrics[idx].text, 36));
                } else {
                    drawText(24.0f, yPositions[slot], FONT_SUBTITLE, COLOR_TEXT_MUTED,
                             truncate(lyrics[idx].text, 44));
                }
            }
        }
    } else {
        // Metro Now Playing View
        const Track& tr = *state.currentTrack;

        // Sharp Metro Album Art Tile (104 x 104) — real JPEG / ID3v2 texture or Metro monogram fallback
        float tileX = 14.0f;
        float tileY = 46.0f;
        float tileS = 104.0f;
        bool drewArt = false;
        if (state.coverArt && state.coverArt->isLoaded()) {
            C2D_Image img = state.coverArt->image();
            if (img.tex && img.subtex && img.subtex->width > 0 && img.subtex->height > 0) {
                float sx = tileS / static_cast<float>(img.subtex->width);
                float sy = tileS / static_cast<float>(img.subtex->height);
                C2D_DrawImageAt(img, tileX, tileY, 0.35f, nullptr, sx, sy);
                C2D_DrawRectSolid(tileX, tileY + tileS - 3.0f, 0.4f, tileS, 3.0f, accent);
                drewArt = true;
            }
        }
        if (!drewArt) {
            u32 tileBg = hashTileColor(tr.title + tr.artist);
            C2D_DrawRectSolid(tileX, tileY, 0.3f, tileS, tileS, tileBg);
            C2D_DrawRectSolid(tileX, tileY + tileS - 6.0f, 0.35f, tileS, 6.0f, accent);
            drawText(tileX + 10.0f, tileY + tileS - 36.0f, 0.78f, C2D_Color32(0xFF, 0xFF, 0xFF, 0xE6),
                     buildMonogram(tr.title));
        }

        // Right-side Track Metadata + Shuffle / Repeat Badges
        float metaX = 132.0f;
        std::string npHeader = "NOW PLAYING";
        if (state.settings.shuffle) npHeader += "  •  SHUF";
        if (state.settings.repeat == RepeatMode::One) npHeader += "  •  REP 1";
        else if (state.settings.repeat == RepeatMode::All) npHeader += "  •  REP";
        drawText(metaX, 44.0f, FONT_CAPTION, COLOR_TEXT_MUTED, npHeader);
        drawText(metaX, 60.0f, FONT_TITLE_LG, COLOR_TEXT_PRIMARY, truncate(tr.title, 22));
        drawText(metaX, 88.0f, FONT_ROW_TITLE, COLOR_TEXT_SECOND, truncate(tr.artist, 28));
        drawText(metaX, 108.0f, FONT_CAPTION, COLOR_TEXT_MUTED, truncate(tr.album, 32));

        // Live 7-Band Metro Equalizer + Format Badge
        float visX = metaX;
        float visBaseY = 148.0f;
        for (int b = 0; b < AudioPlayer::kVisBands; ++b) {
            float rawLvl = (state.playing && !state.paused) ? state.visLevels[b] : 0.12f;
            float lvl = std::isfinite(rawLvl) ? std::min(1.0f, std::max(0.0f, rawLvl)) : 0.12f;
            float h = std::max(3.0f, lvl * 20.0f);
            C2D_DrawRectSolid(visX + b * 7.0f, visBaseY - h, 0.35f, 4.0f, h, accent);
        }
        drawText(visX + AudioPlayer::kVisBands * 7.0f + 10.0f, visBaseY - 13.0f, FONT_CAPTION,
                 COLOR_TEXT_MUTED, formatBadge(tr));
    }

    // 3. Status toast (if downloading/searching)
    if (!state.statusBanner.empty()) {
        C2D_DrawRectSolid(14.0f, 174.0f, 0.4f, TOP_WIDTH - 28.0f, 20.0f, COLOR_SURFACE_HI);
        C2D_DrawRectSolid(14.0f, 174.0f, 0.45f, 3.0f, 20.0f, accent);
        drawText(22.0f, 177.0f, FONT_CAPTION, COLOR_TEXT_PRIMARY, truncate(state.statusBanner, 50));
    }

    // 4. Bottom Metro Progress Bar & Nintendo Glyph Hints
    double trackDur = state.currentTrack ? state.currentTrack->durationSec : 0.0;
    double dur = (std::isfinite(state.durationSec) && state.durationSec > 0.0) ? state.durationSec : trackDur;
    float pct = 0.0f;
    if (std::isfinite(dur) && dur > 0.0 && std::isfinite(state.elapsedSec)) {
        pct = static_cast<float>(std::min(1.0, std::max(0.0, state.elapsedSec / dur)));
    }

    float barX = 14.0f;
    float barY = 204.0f;
    float barW = TOP_WIDTH - 28.0f;
    C2D_DrawRectSolid(barX, barY, 0.3f, barW, 3.0f, COLOR_TRACK_BG);
    if (pct > 0.0f) {
        C2D_DrawRectSolid(barX, barY, 0.35f, barW * pct, 3.0f, accent);
    }

    drawText(barX, 212.0f, FONT_CAPTION, COLOR_TEXT_SECOND, formatTime(state.elapsedSec));

    std::string hint = std::string(GLYPH_Y) + (state.showLyrics ? " art   " : " lyrics   ") +
                       GLYPH_L + "/" + GLYPH_R + " skip   SEL screen";
    drawTextCentered(TOP_WIDTH * 0.5f, 212.0f, FONT_CAPTION, COLOR_TEXT_MUTED, hint);

    drawTextRight(TOP_WIDTH - 14.0f, 212.0f, FONT_CAPTION, COLOR_TEXT_SECOND, formatTime(dur));
}

void Renderer::renderBottomScreen(const RenderState& state, u32 accent) {
    // 1. Sliding Windows Phone 7 Metro Pivot Header (active tab on left, next tabs sliding right)
    static constexpr const char* kTabLabels[6] = {"queue", "home", "library", "sd card", "search", "settings"};
    int activeIdx = static_cast<int>(state.activeTab);
    float cursorX = 10.0f;
    for (int offset = 0; offset < 5; ++offset) {
        int idx = ((activeIdx + offset) % 6 + 6) % 6;
        bool isActive = (offset == 0);
        float scale = isActive ? 0.58f : 0.48f;
        drawText(cursorX, isActive ? 5.0f : 8.0f, scale,
                 isActive ? COLOR_TEXT_PRIMARY : COLOR_TEXT_DIM, kTabLabels[idx]);
        if (isActive) {
            C2D_DrawRectSolid(cursorX, BOT_PIVOT_H - 2.0f, 0.35f, 48.0f, 2.0f, accent);
        }
        cursorX += (isActive ? 74.0f : 62.0f);
        if (cursorX > BOT_WIDTH - 10.0f) break;
    }
    C2D_DrawRectSolid(0.0f, BOT_PIVOT_H, 0.3f, BOT_WIDTH, 1.0f, COLOR_DIVIDER);

    // 2. Content Body (y: 34 .. 195)
    float bodyY = BOT_PIVOT_H + 4.0f;
    int safeScroll = std::max(0, state.scrollOffset);

    if (state.activeTab == PivotTab::Settings) {
        struct SettingRow {
            const char* label;
            std::string value;
            bool on;
        };
        const char* repeatStr = (state.settings.repeat == RepeatMode::Off) ? "OFF"
                              : (state.settings.repeat == RepeatMode::All) ? "ALL" : "ONE";
        SettingRow rows[8] = {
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
            if (idx < 0 || idx >= 8) break;
            float ry = bodyY + i * ROW_HEIGHT;
            bool sel = (idx == state.selectedIndex);
            if (sel) {
                C2D_DrawRectSolid(0.0f, ry, 0.25f, BOT_WIDTH, ROW_HEIGHT - 2.0f, COLOR_SURFACE);
                C2D_DrawRectSolid(0.0f, ry, 0.35f, 3.0f, ROW_HEIGHT - 2.0f, accent);
            }
            drawText(12.0f, ry + 10.0f, FONT_SUBTITLE,
                     sel ? COLOR_TEXT_PRIMARY : COLOR_TEXT_SECOND, rows[idx].label);
            // Metro flat toggle badge
            float pillX = BOT_WIDTH - 74.0f;
            u32 pillCol = rows[idx].on ? accent : COLOR_TRACK_BG;
            C2D_DrawRectSolid(pillX, ry + 9.0f, 0.3f, 62.0f, 18.0f, pillCol);
            drawTextCentered(pillX + 31.0f, ry + 11.0f, FONT_CAPTION, COLOR_TEXT_PRIMARY, rows[idx].value);
        }
    } else if (state.activeTab == PivotTab::Library && !state.inPlaylistDetail) {
        if (!state.signedIn) {
            // Metro Sign-In Setup Guide
            C2D_DrawRectSolid(10.0f, bodyY + 6.0f, 0.3f, 3.0f, 128.0f, accent);
            drawText(20.0f, bodyY + 6.0f, FONT_ROW_TITLE, COLOR_TEXT_PRIMARY, "Sync Google Playlists");
            drawText(20.0f, bodyY + 28.0f, FONT_CAPTION, COLOR_TEXT_SECOND, "1. Sign in to music.youtube.com on PC/phone");
            drawText(20.0f, bodyY + 46.0f, FONT_CAPTION, COLOR_TEXT_SECOND, "2. Export cookies.txt (or Cookie header)");
            drawText(20.0f, bodyY + 64.0f, FONT_CAPTION, COLOR_TEXT_SECOND, "3. Copy to:");
            drawText(20.0f, bodyY + 80.0f, FONT_CAPTION, accent, "sdmc:/3ds/ytm-3ds/cookies.txt");
            drawText(20.0f, bodyY + 106.0f, FONT_SUBTITLE, COLOR_TEXT_PRIMARY,
                     std::string("Press ") + GLYPH_A + " to reload account");
        } else {
            const auto* playlists = state.visiblePlaylists;
            if (!playlists || playlists->empty()) {
                drawText(14.0f, bodyY + 24.0f, FONT_SUBTITLE, COLOR_TEXT_MUTED,
                         std::string("Press ") + GLYPH_A + " to load your playlists");
            } else {
                for (int i = 0; i < VISIBLE_ROWS; ++i) {
                    int idx = safeScroll + i;
                    if (idx < 0 || idx >= static_cast<int>(playlists->size())) break;
                    const Playlist& pl = (*playlists)[idx];
                    float ry = bodyY + i * ROW_HEIGHT;
                    bool sel = (idx == state.selectedIndex);

                    if (sel) {
                        C2D_DrawRectSolid(0.0f, ry, 0.25f, BOT_WIDTH, ROW_HEIGHT - 2.0f, COLOR_SURFACE);
                        C2D_DrawRectSolid(0.0f, ry, 0.35f, 3.0f, ROW_HEIGHT - 2.0f, accent);
                    }

                    drawText(12.0f, ry + 4.0f, FONT_ROW_TITLE,
                             sel ? COLOR_TEXT_PRIMARY : COLOR_TEXT_SECOND, truncate(pl.title, 25));
                    drawText(12.0f, ry + 21.0f, FONT_CAPTION, COLOR_TEXT_MUTED,
                             truncate(pl.subtitle.empty() ? "Playlist" : pl.subtitle, 28));
                    drawTextRight(BOT_WIDTH - 10.0f, ry + 13.0f, FONT_CAPTION, COLOR_TEXT_DIM,
                                  std::string(GLYPH_X) + " DL  >");
                }
            }
        }
    } else {
        float listStartY = bodyY;
        int maxRows = VISIBLE_ROWS;

        if (state.activeTab == PivotTab::Search) {
            // Metro Search Input Box (y: 36 .. 64)
            C2D_DrawRectSolid(10.0f, bodyY, 0.3f, BOT_WIDTH - 20.0f, 26.0f, COLOR_SURFACE_HI);
            C2D_DrawRectSolid(10.0f, bodyY + 25.0f, 0.35f, BOT_WIDTH - 20.0f, 1.5f, accent);
            std::string boxText = state.searchQuery.empty()
                ? (std::string("Tap here or ") + GLYPH_X + " to search YouTube Music")
                : ("Search: " + truncate(state.searchQuery, 26));
            drawText(16.0f, bodyY + 5.0f, FONT_SUBTITLE,
                     state.searchQuery.empty() ? COLOR_TEXT_MUTED : COLOR_TEXT_PRIMARY, boxText);
            listStartY = bodyY + 30.0f;
            maxRows = 3;
        } else if (state.activeTab == PivotTab::Library && state.inPlaylistDetail) {
            // Playlist Detail Back Header (y: 36 .. 62)
            C2D_DrawRectSolid(0.0f, bodyY, 0.3f, BOT_WIDTH, 24.0f, COLOR_SURFACE_HI);
            C2D_DrawRectSolid(0.0f, bodyY, 0.35f, 3.0f, 24.0f, accent);
            drawText(10.0f, bodyY + 4.0f, FONT_SUBTITLE, COLOR_TEXT_PRIMARY,
                     "< " + truncate(state.openPlaylistTitle, 22));
            drawTextRight(BOT_WIDTH - 10.0f, bodyY + 5.0f, FONT_CAPTION, COLOR_TEXT_MUTED,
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
            drawText(14.0f, listStartY + 24.0f, FONT_SUBTITLE, COLOR_TEXT_MUTED, emptyMsg);
        } else {
            for (int i = 0; i < maxRows; ++i) {
                int idx = safeScroll + i;
                if (idx < 0 || idx >= static_cast<int>(tracks->size())) break;
                const Track& item = (*tracks)[idx];
                float ry = listStartY + i * ROW_HEIGHT;
                bool sel = (idx == state.selectedIndex);
                bool isNow = state.hasTrack && state.currentTrack && (item.id == state.currentTrack->id);

                if (sel) {
                    C2D_DrawRectSolid(0.0f, ry, 0.25f, BOT_WIDTH, ROW_HEIGHT - 2.0f, COLOR_SURFACE);
                    C2D_DrawRectSolid(0.0f, ry, 0.35f, 3.0f, ROW_HEIGHT - 2.0f, accent);
                } else if (isNow) {
                    C2D_DrawRectSolid(0.0f, ry, 0.35f, 3.0f, ROW_HEIGHT - 2.0f, COLOR_TEXT_MUTED);
                }

                drawText(12.0f, ry + 4.0f, FONT_ROW_TITLE,
                         isNow ? accent : (sel ? COLOR_TEXT_PRIMARY : COLOR_TEXT_SECOND),
                         truncate(item.title, 26));
                drawText(12.0f, ry + 21.0f, FONT_CAPTION, COLOR_TEXT_MUTED,
                         truncate(item.artist, 28));

                std::string rightMeta = std::string(item.cached ? "SD " : "NET ") +
                                        (item.durationSec > 0.0 ? formatTime(item.durationSec) : "");
                drawTextRight(BOT_WIDTH - 10.0f, ry + 13.0f, FONT_CAPTION, COLOR_TEXT_DIM, rightMeta);
            }
        }
    }

    // 3. Metro Application Bar (y: 196 .. 240) — real anti-aliased tex3ds icon sprites
    float barTop = BOT_HEIGHT - BOT_APPBAR_H;
    C2D_DrawRectSolid(0.0f, barTop, 0.3f, BOT_WIDTH, 1.0f, COLOR_DIVIDER);
    C2D_DrawRectSolid(0.0f, barTop + 1.0f, 0.25f, BOT_WIDTH, BOT_APPBAR_H - 1.0f, COLOR_BG);

    float cy = barTop + BOT_APPBAR_H * 0.5f;

    // Prev button (cx = 52)
    drawCircleOutline(52.0f, cy, 15.0f, 1.6f, COLOR_TEXT_SECOND, COLOR_BG);
    drawIconCentered(icons_prev_idx, 52.0f, cy, 18.0f);

    // Play / Pause button (cx = 128, filled Metro accent)
    C2D_DrawCircleSolid(128.0f, cy, 0.4f, 17.0f, accent);
    drawIconCentered((state.playing && !state.paused) ? icons_pause_idx : icons_play_idx,
                     128.0f, cy, 20.0f);

    // Next button (cx = 204)
    drawCircleOutline(204.0f, cy, 15.0f, 1.6f, COLOR_TEXT_SECOND, COLOR_BG);
    drawIconCentered(icons_next_idx, 204.0f, cy, 18.0f);

    // Pocket Screen-Off / Sleep button (cx = 276)
    drawCircleOutline(276.0f, cy, 15.0f, 1.6f, COLOR_TEXT_MUTED, COLOR_SURFACE);
    drawIconCentered(icons_sleep_idx, 276.0f, cy, 18.0f);
}

} // namespace ytm

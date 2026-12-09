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

u32 readableTextOn(u32 bg) {
    auto lin = [](unsigned v) {
        float s = static_cast<float>(v) / 255.0f;
        return (s <= 0.03928f) ? s / 12.92f : std::pow((s + 0.055f) / 1.055f, 2.4f);
    };
    unsigned r = (bg >> 24) & 0xFFu;
    unsigned g = (bg >> 16) & 0xFFu;
    unsigned b = (bg >> 8) & 0xFFu;
    float lum = 0.2126f * lin(r) + 0.7152f * lin(g) + 0.0722f * lin(b);
    float contrastBlack = (lum + 0.05f) / 0.05f;
    float contrastWhite = 1.05f / (lum + 0.05f);
    return contrastBlack >= contrastWhite ? C2D_Color32(0x00, 0x00, 0x00, 0xFF)
                                          : C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF);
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

u32 Renderer::accentTextColorForIndex(int idx) {
    // Lightened text-only variants for magenta/violet so small accent text
    // on black clears 4.5:1; fills keep the saturated accent.
    int norm = ((idx % 6) + 6) % 6;
    if (norm == 4) return C2D_Color32(0xFF, 0x6B, 0xAC, 0xFF);
    if (norm == 5) return C2D_Color32(0xC7, 0x7D, 0xFF, 0xFF);
    return accentColorForIndex(idx);
}

const char* Renderer::accentNameForIndex(int idx) {
    static constexpr const char* kNames[6] = {
        "YTM Red", "WP Cyan", "Metro Lime", "Amber", "Magenta", "Violet"
    };
    return kNames[(idx % 6 + 6) % 6];
}

const char* Renderer::wallpaperNameFor(AeroWallpaper wp) {
    switch (wp) {
        case AeroWallpaper::AsadalWater: return "ASADAL WATER";
        case AeroWallpaper::AsadalEco:   return "ASADAL ECO";
        case AeroWallpaper::Aurora:
        default:                         return "VISTA AURORA";
    }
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
    m_measureBuf = C2D_TextBufNew(512);
    if (!m_topTarget || !m_botTarget || !m_textBuf || !m_measureBuf) {
        if (m_textBuf) { C2D_TextBufDelete(m_textBuf); m_textBuf = nullptr; }
        if (m_measureBuf) { C2D_TextBufDelete(m_measureBuf); m_measureBuf = nullptr; }
        m_topTarget = nullptr;
        m_botTarget = nullptr;
        C2D_Fini();
        C3D_Fini();
        return false;
    }

    // Load authentic Nintendo 3DS System Font (Rodin / CBFNT) and sprite sheets.
    // The selected Aero wallpaper pair loads lazily in ensureAeroWallpaper().
    m_systemFont  = C2D_FontLoadSystem(CFG_REGION_USA);
    m_iconSheet   = C2D_SpriteSheetLoad("romfs:/gfx/icons.t3x");
    m_aeroSheet   = C2D_SpriteSheetLoad("romfs:/gfx/aero.t3x");
    if (!m_iconSheet || !m_aeroSheet) {
        if (m_iconSheet) C2D_SpriteSheetFree(m_iconSheet);
        if (m_aeroSheet) C2D_SpriteSheetFree(m_aeroSheet);
        m_iconSheet = nullptr;
        m_aeroSheet = nullptr;
        if (m_systemFont) { C2D_FontFree(m_systemFont); m_systemFont = nullptr; }
        if (m_textBuf) { C2D_TextBufDelete(m_textBuf); m_textBuf = nullptr; }
        if (m_measureBuf) { C2D_TextBufDelete(m_measureBuf); m_measureBuf = nullptr; }
        m_topTarget = nullptr;
        m_botTarget = nullptr;
        C2D_Fini();
        C3D_Fini();
        return false;
    }
    m_eqPeaks.fill(0.12f);

    m_initialized = true;
    return true;
}

void Renderer::shutdown() {
    if (!m_initialized) return;
    if (m_aeroBgSheet) {
        C2D_SpriteSheetFree(m_aeroBgSheet);
        m_aeroBgSheet = nullptr;
    }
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
    if (m_measureBuf) {
        C2D_TextBufDelete(m_measureBuf);
        m_measureBuf = nullptr;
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

void Renderer::ensureAeroWallpaper(AeroWallpaper wp) {
    int want = static_cast<int>(wp);
    if (m_loadedWallpaper == want) return;
    if (m_attemptedWallpaper == want) return; // failed once; keep previous sheet
    const char* path = "romfs:/gfx/aero_bg_aurora.t3x";
    if (wp == AeroWallpaper::AsadalWater) path = "romfs:/gfx/aero_bg_asadal_water.t3x";
    else if (wp == AeroWallpaper::AsadalEco) path = "romfs:/gfx/aero_bg_asadal_eco.t3x";
    C2D_SpriteSheet sheet = C2D_SpriteSheetLoad(path);
    if (!sheet || C2D_SpriteSheetCount(sheet) < 2) {
        if (sheet) C2D_SpriteSheetFree(sheet);
        m_attemptedWallpaper = want;
        return;
    }
    // Sprite 0 must be the 400x240 top screen, sprite 1 the 320x240 bottom
    // screen. A swapped packing order fails loudly here instead of
    // stretching one screen's art across the other.
    C2D_Image topImg = C2D_SpriteSheetGetImage(sheet, 0);
    C2D_Image botImg = C2D_SpriteSheetGetImage(sheet, 1);
    bool dimsOk = topImg.subtex && botImg.subtex &&
                  topImg.subtex->width == 400 && topImg.subtex->height == 240 &&
                  botImg.subtex->width == 320 && botImg.subtex->height == 240;
    if (!dimsOk) {
        C2D_SpriteSheetFree(sheet);
        m_attemptedWallpaper = want;
        return;
    }
    if (m_aeroBgSheet) C2D_SpriteSheetFree(m_aeroBgSheet);
    m_aeroBgSheet = sheet;
    m_loadedWallpaper = want;
    m_attemptedWallpaper = -1;
}

void Renderer::drawText(float x, float y, float scale, u32 color, const std::string& text) {
    if (text.empty() || !m_textBuf) return;
    C2D_Text t;
    bool parsedOk = m_systemFont ? C2D_TextFontParse(&t, m_systemFont, m_textBuf, text.c_str())
                                 : C2D_TextParse(&t, m_textBuf, text.c_str());
    if (!parsedOk) { ++m_textDrops; return; }
    C2D_DrawText(&t, C2D_WithColor, x, y, 0.72f, scale, scale, color);
}

void Renderer::drawTextRight(float rightX, float y, float scale, u32 color, const std::string& text) {
    if (text.empty() || !m_textBuf) return;
    C2D_Text t;
    bool parsedOk = m_systemFont ? C2D_TextFontParse(&t, m_systemFont, m_textBuf, text.c_str())
                                 : C2D_TextParse(&t, m_textBuf, text.c_str());
    if (!parsedOk) { ++m_textDrops; return; }
    float w = 0.0f, h = 0.0f;
    C2D_TextGetDimensions(&t, scale, scale, &w, &h);
    C2D_DrawText(&t, C2D_WithColor, rightX - w, y, 0.72f, scale, scale, color);
}

void Renderer::drawTextCentered(float centerX, float y, float scale, u32 color, const std::string& text) {
    if (text.empty() || !m_textBuf) return;
    C2D_Text t;
    bool parsedOk = m_systemFont ? C2D_TextFontParse(&t, m_systemFont, m_textBuf, text.c_str())
                                 : C2D_TextParse(&t, m_textBuf, text.c_str());
    if (!parsedOk) { ++m_textDrops; return; }
    float w = 0.0f, h = 0.0f;
    C2D_TextGetDimensions(&t, scale, scale, &w, &h);
    C2D_DrawText(&t, C2D_WithColor, centerX - w * 0.5f, y, 0.72f, scale, scale, color);
}

void Renderer::drawTextGlass(float x, float y, float scale, const std::string& text) {
    if (text.empty() || !m_textBuf) return;
    C2D_Text t;
    bool parsedOk = m_systemFont ? C2D_TextFontParse(&t, m_systemFont, m_textBuf, text.c_str())
                                 : C2D_TextParse(&t, m_textBuf, text.c_str());
    if (!parsedOk) { ++m_textDrops; return; }
    C2D_DrawText(&t, C2D_WithColor, x, y + 1.0f, 0.71f, scale, scale, AERO_TEXT_SHADOW);
    C2D_DrawText(&t, C2D_WithColor, x, y, 0.72f, scale, scale, AERO_TEXT_GLASS);
}

void Renderer::drawTextGlassRight(float rightX, float y, float scale, const std::string& text) {
    if (text.empty() || !m_textBuf) return;
    C2D_Text t;
    bool parsedOk = m_systemFont ? C2D_TextFontParse(&t, m_systemFont, m_textBuf, text.c_str())
                                 : C2D_TextParse(&t, m_textBuf, text.c_str());
    if (!parsedOk) { ++m_textDrops; return; }
    float w = 0.0f, h = 0.0f;
    C2D_TextGetDimensions(&t, scale, scale, &w, &h);
    C2D_DrawText(&t, C2D_WithColor, rightX - w, y + 1.0f, 0.71f, scale, scale, AERO_TEXT_SHADOW);
    C2D_DrawText(&t, C2D_WithColor, rightX - w, y, 0.72f, scale, scale, AERO_TEXT_GLASS);
}

void Renderer::drawTextGlassCentered(float centerX, float y, float scale, const std::string& text) {
    if (text.empty() || !m_textBuf) return;
    C2D_Text t;
    bool parsedOk = m_systemFont ? C2D_TextFontParse(&t, m_systemFont, m_textBuf, text.c_str())
                                 : C2D_TextParse(&t, m_textBuf, text.c_str());
    if (!parsedOk) { ++m_textDrops; return; }
    float w = 0.0f, h = 0.0f;
    C2D_TextGetDimensions(&t, scale, scale, &w, &h);
    float x = centerX - w * 0.5f;
    C2D_DrawText(&t, C2D_WithColor, x, y + 1.0f, 0.71f, scale, scale, AERO_TEXT_SHADOW);
    C2D_DrawText(&t, C2D_WithColor, x, y, 0.72f, scale, scale, AERO_TEXT_GLASS);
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

void Renderer::drawAeroBgSprite(size_t idx, float x, float y, float z, float w, float h) {
    if (!m_aeroBgSheet || idx >= C2D_SpriteSheetCount(m_aeroBgSheet)) return;
    C2D_Image img = C2D_SpriteSheetGetImage(m_aeroBgSheet, idx);
    if (!img.tex || !img.subtex || img.subtex->width == 0 || img.subtex->height == 0) return;
    float sx = w / static_cast<float>(img.subtex->width);
    float sy = h / static_cast<float>(img.subtex->height);
    C2D_DrawImageAt(img, x, y, z, nullptr, sx, sy);
}

void Renderer::drawAeroSpriteClippedLeft(size_t idx, float x, float y, float z, float w, float h, float ratio) {
    if (ratio <= 0.001f || !m_aeroSheet || idx >= C2D_SpriteSheetCount(m_aeroSheet)) return;
    if (ratio > 1.0f) ratio = 1.0f;
    C2D_Image img = C2D_SpriteSheetGetImage(m_aeroSheet, idx);
    if (!img.tex || !img.subtex || img.subtex->width == 0 || img.subtex->height == 0) return;

    Tex3DS_SubTexture sub = *img.subtex;
    if (Tex3DS_SubTextureRotated(img.subtex)) {
        sub.bottom = sub.top + (sub.bottom - sub.top) * ratio;
    } else {
        sub.right = sub.left + (sub.right - sub.left) * ratio;
    }
    float clippedW = w * ratio;
    sub.width = std::max<u16>(1, static_cast<u16>(std::round(static_cast<float>(img.subtex->width) * ratio)));

    C2D_Image clippedImg{img.tex, &sub};
    float sx = clippedW / static_cast<float>(sub.width);
    float sy = h / static_cast<float>(sub.height);
    C2D_DrawImageAt(clippedImg, x, y, z, nullptr, sx, sy);
}

void Renderer::drawAeroSpriteClippedBottom(size_t idx, float x, float y, float z, float w, float h, float ratio) {
    if (ratio <= 0.001f || !m_aeroSheet || idx >= C2D_SpriteSheetCount(m_aeroSheet)) return;
    if (ratio > 1.0f) ratio = 1.0f;
    C2D_Image img = C2D_SpriteSheetGetImage(m_aeroSheet, idx);
    if (!img.tex || !img.subtex || img.subtex->width == 0 || img.subtex->height == 0) return;

    Tex3DS_SubTexture sub = *img.subtex;
    if (Tex3DS_SubTextureRotated(img.subtex)) {
        sub.left = sub.right - (sub.right - sub.left) * ratio;
    } else {
        sub.top = sub.bottom + (sub.top - sub.bottom) * ratio;
    }
    float clippedH = h * ratio;
    sub.height = std::max<u16>(1, static_cast<u16>(std::round(static_cast<float>(img.subtex->height) * ratio)));

    C2D_Image clippedImg{img.tex, &sub};
    float sx = w / static_cast<float>(sub.width);
    float sy = clippedH / static_cast<float>(sub.height);
    C2D_DrawImageAt(clippedImg, x, y + (h - clippedH), z, nullptr, sx, sy);
}

namespace {

size_t utf8Len(unsigned char c) {
    return (c < 0x80) ? 1u : (c >= 0xF0) ? 4u : (c >= 0xE0) ? 3u : (c >= 0xC0) ? 2u : 1u;
}

size_t countCodepoints(const std::string& s) {
    size_t n = 0;
    for (size_t i = 0; i < s.size();) {
        size_t len = utf8Len(static_cast<unsigned char>(s[i]));
        if (i + len > s.size()) len = 1;
        ++n;
        i += len;
    }
    return n;
}

std::string takeCodepoints(const std::string& s, size_t count) {
    size_t i = 0;
    size_t taken = 0;
    while (i < s.size() && taken < count) {
        size_t len = utf8Len(static_cast<unsigned char>(s[i]));
        if (i + len > s.size()) len = 1;
        i += len;
        ++taken;
    }
    return s.substr(0, i);
}

} // namespace

float Renderer::measureTextWidth(const std::string& s, float scale) {
    if (s.empty()) return 0.0f;
    C2D_TextBuf buf = m_measureBuf;
    if (!buf) return 0.0f; // init guarantees a measure buffer; never touch draw buf
    C2D_TextBufClear(buf);
    C2D_Text t;
    bool ok = m_systemFont ? C2D_TextFontParse(&t, m_systemFont, buf, s.c_str())
                           : C2D_TextParse(&t, buf, s.c_str());
    if (!ok) {
        ++m_textDrops;
        return 1e9f;
    }
    float w = 0.0f, h = 0.0f;
    C2D_TextGetDimensions(&t, scale, scale, &w, &h);
    return w;
}

std::string Renderer::fitText(const std::string& text, float scale, float maxW) {
    if (text.empty() || maxW <= 0.0f) return text;
    float w = measureTextWidth(text, scale);
    if (w <= maxW) return text;
    size_t totalCp = countCodepoints(text);
    size_t keep = (w > 0.0f) ? static_cast<size_t>((static_cast<double>(totalCp) * maxW) / w) : totalCp;
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (keep > totalCp) keep = totalCp;
        std::string cand = (keep > 0) ? takeCodepoints(text, keep) + "..." : std::string("...");
        float cw = measureTextWidth(cand, scale);
        if (cw <= maxW) return cand;
        if (keep == 0) break;
        size_t next = static_cast<size_t>((static_cast<double>(keep) * maxW) / cw);
        if (next >= keep) next = keep - 1;
        keep = next;
    }
    return "...";
}

std::string Renderer::fitTextFull(const std::string& text, float scale, float maxW, float& outScale) {
    outScale = scale;
    while (outScale > 0.22f && measureTextWidth(text, outScale) > maxW) {
        outScale -= 0.04f;
    }
    if (measureTextWidth(text, outScale) > maxW) {
        return fitText(text, outScale, maxW); // visible ellipsis beats clipping
    }
    return text;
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
    u32 accentText = accentTextColorForIndex(state.settings.accentIndex);
    C2D_TextBufClear(m_textBuf);

    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);

    // Top Screen (400 x 240)
    C2D_TargetClear(m_topTarget, COLOR_BG);
    C2D_SceneBegin(m_topTarget);
    if (state.settings.uiTheme == UiTheme::WinVista) {
        renderTopScreenAero(state);
    } else {
        renderTopScreen(state, accent, accentText);
    }

    // Bottom Screen (320 x 240)
    C2D_TargetClear(m_botTarget, COLOR_BG);
    C2D_SceneBegin(m_botTarget);
    if (state.settings.uiTheme == UiTheme::WinVista) {
        renderBottomScreenAero(state);
    } else {
        renderBottomScreen(state, accent, accentText);
    }

    C3D_FrameEnd(0);
}

// ============================================================================
// WIN VISTA THEME (Windows Glass + Windows Mobile 6 QVGA)
// ============================================================================
void Renderer::renderTopScreenAero(const RenderState& state) {
    // 0. Selected Win Vista Wallpaper Backdrop (POV-Ray Aurora or CC BY 4.0 Asadal)
    ensureAeroWallpaper(state.settings.wallpaper);
    drawAeroBgSprite(0, 0.0f, 0.0f, 0.10f, TOP_WIDTH, TOP_HEIGHT);
    if (!m_aeroBgSheet) {
        C2D_DrawRectSolid(0.0f, 0.0f, 0.11f, TOP_WIDTH, TOP_HEIGHT, C2D_Color32(0xB9, 0xD4, 0xE8, 0xFF));
    }

    // 1. Aero Glass Top Status Bar (400x24) over a uniform solid backing so
    // dark glyphs keep contrast across the sprite's light-to-dark seam.
    drawAeroSprite(aero_top_status_bar_idx, 0.0f, 0.0f, 0.20f, TOP_WIDTH, 24.0f);
    C2D_DrawRectSolid(0.0f, 0.0f, 0.21f, TOP_WIDTH, 24.0f, AERO_FROST_BACKING);
    drawAeroSprite(aero_ico_note_idx, 8.0f, 5.5f, 0.30f, 13.0f, 13.0f);
    std::string modeLabel = state.showLyrics ? "YTM-3DS  •  Lyrics" : "YTM-3DS  •  Now Playing";
    drawText(25.0f, 5.0f, FONT_CAPTION, AERO_TEXT_PRIMARY, modeLabel);

    time_t now = time(nullptr);
    long curMin = static_cast<long>(now / 60);
    if (curMin != m_lastClockMinute) {
        m_lastClockMinute = curMin;
        struct tm ltBuf{};
        if (localtime_r(&now, &ltBuf)) {
            snprintf(m_cachedClock, sizeof(m_cachedClock), "%02d:%02d", ltBuf.tm_hour, ltBuf.tm_min);
        }
    }
    int batPct = std::min(100, std::max(0, state.batteryPercent));
    char batBuf[16];
    snprintf(batBuf, sizeof(batBuf), "%d%%%s", batPct, state.charging ? "+" : "");

    if (state.wifiConnected && !state.settings.offlineOnly) {
        C2D_DrawCircleSolid(281.0f, 12.0f, 0.29f, 11.0f, C2D_Color32(0x08, 0x18, 0x28, 0xB0));
        drawAeroSprite(aero_ico_wifi_idx, 274.0f, 5.0f, 0.30f, 14.0f, 14.0f);
        if (!state.settings.proxyUrl.empty()) {
            drawText(224.0f, 6.0f, FONT_MICRO, AERO_TEXT_PRIMARY, "PROXY");
        }
    } else if (state.settings.offlineOnly) {
        drawText(224.0f, 6.0f, FONT_MICRO, AERO_TEXT_PRIMARY, "SD-ONLY");
    } else {
        drawText(224.0f, 6.0f, FONT_MICRO, AERO_TEXT_PRIMARY, "NO NET");
    }
    drawTextRight(334.0f, 5.0f, FONT_CAPTION, AERO_TEXT_PRIMARY, m_cachedClock);
    drawAeroSpriteClippedLeft(aero_ico_battery_idx, 339.0f, 5.5f, 0.30f, 20.0f, 13.0f,
                              static_cast<float>(batPct) / 100.0f);
    drawTextRight(395.0f, 5.0f, FONT_CAPTION, AERO_TEXT_PRIMARY, batBuf);

    // 2. Translucent Aero Glass Main Stage Card (384x180 + drop shadow + high-readability frost backing)
    drawAeroSprite(aero_top_glass_card_shadow_idx, 6.0f, 27.0f, 0.22f, 392.0f, 186.0f);
    C2D_DrawRectSolid(14.0f, 31.0f, 0.23f, 372.0f, 174.0f, AERO_FROST_BACKING);

    if (!state.hasTrack || !state.currentTrack) {
        // Ready / Welcome State inside Aero Glass Frame
        drawAeroSprite(aero_album_glass_frame_shadow_idx, 18.0f, 35.0f, 0.30f, 128.0f, 128.0f);
        drawAeroSprite(aero_cover_oxygen_disc_idx, 24.0f, 41.0f, 0.35f, 112.0f, 112.0f);
        drawAeroSprite(aero_album_gloss_overlay_idx, 24.0f, 41.0f, 0.40f, 112.0f, 112.0f);

        drawText(152.0f, 38.0f, FONT_TITLE_LG, AERO_TEXT_PRIMARY, "Ready to Play");
        drawText(152.0f, 64.0f, FONT_SUBTITLE, AERO_TEXT_SECOND, "Drop MP3 / Opus / WebM in:");
        drawText(152.0f, 84.0f, FONT_CAPTION, AERO_ACCENT_BLUE, "sdmc:/3ds/ytm-3ds/music/");
        drawText(152.0f, 106.0f, FONT_CAPTION, AERO_TEXT_MUTED, "Or open Search / Library on");
        drawText(152.0f, 122.0f, FONT_CAPTION, AERO_TEXT_MUTED, "the bottom touchscreen.");
        if (state.statusBanner.empty()) {
            drawText(152.0f, 136.0f, FONT_MICRO, AERO_TEXT_MUTED, "Close 3DS / 2DS lid for Pocket Mode.");
        }
    } else if (state.showLyrics) {
        const Track& tr = *state.currentTrack;

        // Compact mini header with album art thumb & LRC SYNC pill
        bool drewMini = false;
        if (state.coverArt && state.coverArt->isLoaded()) {
            C2D_Image img = state.coverArt->image();
            if (img.tex && img.subtex && img.subtex->width > 0 && img.subtex->height > 0) {
                float sx = 20.0f / static_cast<float>(img.subtex->width);
                float sy = 20.0f / static_cast<float>(img.subtex->height);
                C2D_DrawImageAt(img, 20.0f, 35.0f, 0.36f, nullptr, sx, sy);
                drewMini = true;
            }
        }
        if (!drewMini) {
            drawAeroSprite(aero_cover_oxygen_disc_idx, 20.0f, 35.0f, 0.36f, 20.0f, 20.0f);
        }
        drawText(46.0f, 38.0f, FONT_SUBTITLE, AERO_TEXT_PRIMARY,
                 fitText(tr.title + " - " + tr.artist, FONT_SUBTITLE, 260.0f));
        drawAeroSprite(aero_pill_badge_green_idx, 314.0f, 37.0f, 0.35f, 66.0f, 16.0f);
        drawTextCentered(347.0f, 39.0f, FONT_MICRO, AERO_TEXT_PRIMARY, "LRC SYNC");
        C2D_DrawRectSolid(20.0f, 59.0f, 0.32f, 360.0f, 1.0f, AERO_ROW_DIVIDER);

        if (!state.currentLyrics || state.currentLyrics->empty()) {
            drawTextCentered(TOP_WIDTH * 0.5f, 88.0f, FONT_ROW_TITLE, AERO_TEXT_SECOND, "No synced lyrics found");
            drawTextCentered(TOP_WIDTH * 0.5f, 112.0f, FONT_CAPTION, AERO_TEXT_MUTED,
                             "Add a .lrc file on SD or connect to Wi-Fi.");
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

            float slotY[3] = {66.0f, 96.0f, 132.0f};
            if (!state.statusBanner.empty()) {
                slotY[0] = 64.0f;
                slotY[1] = 88.0f;
                slotY[2] = 112.0f;
            }
            int startLine = activeIdx - 1;
            for (int slot = 0; slot < 3; ++slot) {
                int idx = startLine + slot;
                if (idx < 0 || idx >= static_cast<int>(lyrics.size())) continue;
                bool isCurrent = (idx == activeIdx);
                if (isCurrent) {
                    drawAeroSprite(aero_lyrics_active_pill_idx, 22.0f, slotY[slot] - 4.0f, 0.35f, 356.0f, 32.0f);
                    drawText(32.0f, slotY[slot] + 2.0f, FONT_LYRIC_NOW, AERO_TEXT_PRIMARY,
                              fitText(lyrics[idx].text, FONT_LYRIC_NOW, 340.0f));
                } else {
                    drawText(32.0f, slotY[slot] + 2.0f, FONT_SUBTITLE, AERO_TEXT_MUTED,
                              fitText(lyrics[idx].text, FONT_SUBTITLE, 340.0f));
                }
            }
        }
    } else {
        const Track& tr = *state.currentTrack;

        // Album Art inside Raytraced/Rendered Aero Glass Jewel-Case Frame (128x128 frame, 112x112 art)
        drawAeroSprite(aero_album_glass_frame_shadow_idx, 18.0f, 35.0f, 0.30f, 128.0f, 128.0f);
        bool drewArt = false;
        if (state.coverArt && state.coverArt->isLoaded()) {
            C2D_Image img = state.coverArt->image();
            if (img.tex && img.subtex && img.subtex->width > 0 && img.subtex->height > 0) {
                float sx = 112.0f / static_cast<float>(img.subtex->width);
                float sy = 112.0f / static_cast<float>(img.subtex->height);
                C2D_DrawImageAt(img, 24.0f, 41.0f, 0.35f, nullptr, sx, sy);
                drewArt = true;
            }
        }
        if (!drewArt) {
            // KDE Oxygen LGPL iridescent glass CD + luminous green music note fallback
            drawAeroSprite(aero_cover_oxygen_disc_idx, 24.0f, 41.0f, 0.35f, 112.0f, 112.0f);
        }
        // Translucent jewel-case diagonal glass reflection sheen over cover art
        drawAeroSprite(aero_album_gloss_overlay_idx, 24.0f, 41.0f, 0.40f, 112.0f, 112.0f);

        // Right-Side Track Metadata
        float metaX = 152.0f;
        drawText(metaX, 35.0f, FONT_TITLE_LG, AERO_TEXT_PRIMARY, fitText(tr.title, FONT_TITLE_LG, 228.0f));
        drawText(metaX, 57.0f, FONT_ROW_TITLE, AERO_TEXT_SECOND, fitText(tr.artist, FONT_ROW_TITLE, 228.0f));
        drawText(metaX, 75.0f, FONT_CAPTION, AERO_TEXT_MUTED, fitText(tr.album, FONT_CAPTION, 228.0f));

        // Glossy Source Pill Badge (SD Green / YTM Blue) + Queue Position / Modes
        bool isSd = (tr.source == TrackSource::LocalSD);
        drawAeroSprite(isSd ? aero_pill_badge_green_idx : aero_pill_badge_blue_idx,
                       metaX, 92.0f, 0.35f, 82.0f, 17.0f);
        C2D_DrawRectSolid(metaX, 92.0f, 0.36f, 82.0f, 17.0f,
                          isSd ? C2D_Color32(0xBF, 0xE8, 0xC8, 0xFF)
                               : C2D_Color32(0xBF, 0xE3, 0xF7, 0xFF));
        drawTextCentered(metaX + 41.0f, 94.0f, FONT_MICRO, AERO_TEXT_PRIMARY, formatBadge(tr));

        std::string extraMeta;
        if (state.queueIndex >= 0 && state.queueCount > 0) {
            extraMeta = "Track " + std::to_string(state.queueIndex + 1) + "/" + std::to_string(state.queueCount);
        }
        if (state.settings.shuffle) extraMeta += " • SHUF";
        if (state.settings.repeat == RepeatMode::One) extraMeta += " • REP1";
        else if (state.settings.repeat == RepeatMode::All) extraMeta += " • REP";
        if (!extraMeta.empty()) {
            drawText(metaX + 88.0f, 94.5f, FONT_MICRO, AERO_TEXT_MUTED, fitText(extraMeta, FONT_MICRO, 140.0f));
        }

        // Live 7-Band Luminous Windows 7 Green/Aqua Glossy Equalizer (Real PNG Bars + Floating Peaks!)
        float eqStartX = metaX;
        float eqTopY = 114.0f;
        float eqW = 22.0f;
        float eqH = !state.statusBanner.empty() ? 30.0f : 48.0f;
        for (int b = 0; b < AudioPlayer::kVisBands; ++b) {
            float rawLvl = (state.playing && !state.paused) ? state.visLevels[b] : 0.08f;
            float lvl = std::isfinite(rawLvl) ? std::min(1.0f, std::max(0.08f, rawLvl)) : 0.08f;
            if (lvl >= m_eqPeaks[b]) {
                m_eqPeaks[b] = lvl;
            } else {
                m_eqPeaks[b] = std::max(lvl, m_eqPeaks[b] - 0.012f);
            }
            float bx = eqStartX + b * 29.0f;
            drawAeroSpriteClippedBottom(aero_eq_bar_idx, bx, eqTopY, 0.36f, eqW, eqH, lvl);
            float peakY = eqTopY + eqH - std::max(4.0f, m_eqPeaks[b] * eqH);
            drawAeroSprite(aero_eq_peak_idx, bx, peakY, 0.40f, eqW, 4.0f);
        }
    }

    // 3. Optional Status Toast Overlay (buffering / downloading / searching)
    if (!state.statusBanner.empty()) {
        if (state.bannerIsError) {
            C2D_DrawRectSolid(20.0f, 144.0f, 0.55f, 360.0f, 22.0f, COLOR_ERROR);
            drawText(28.0f, 147.0f, FONT_CAPTION, C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF),
                     "! " + fitText(state.statusBanner, FONT_CAPTION, 330.0f));
        } else {
            drawAeroSprite(aero_lyrics_active_pill_idx, 20.0f, 144.0f, 0.55f, 360.0f, 22.0f);
            drawText(28.0f, 147.0f, FONT_CAPTION, AERO_TEXT_PRIMARY, fitText(state.statusBanner, FONT_CAPTION, 344.0f));
        }
    }

    // 4. Luminous Windows 7 Green/Aqua Glossy Progress Bar (Real PNG Track + Clipped Fill)
    double trackDur = state.currentTrack ? state.currentTrack->durationSec : 0.0;
    double dur = (std::isfinite(state.durationSec) && state.durationSec > 0.0) ? state.durationSec : trackDur;
    float pct = 0.0f;
    if (std::isfinite(dur) && dur > 0.0 && std::isfinite(state.elapsedSec)) {
        pct = static_cast<float>(std::min(1.0, std::max(0.0, state.elapsedSec / dur)));
    }

    drawAeroSprite(aero_prog_track_idx, 22.0f, 170.0f, 0.35f, 356.0f, 13.0f);
    if (pct > 0.002f) {
        drawAeroSpriteClippedLeft(aero_prog_fill_idx, 23.0f, 171.0f, 0.38f, 354.0f, 11.0f, pct);
    }

    drawText(22.0f, 185.0f, FONT_CAPTION, AERO_TEXT_PRIMARY, formatTime(state.elapsedSec));
    std::string stateStr;
    if (state.busy && !state.hasTrack) stateStr = "Loading";
    else if (!state.hasTrack) stateStr = "Idle";
    else if (state.playing && !state.paused) stateStr = "Playing";
    else if (state.busy) stateStr = "Buffering";
    else stateStr = "Paused";
    if (state.signedIn) stateStr += "  •  Google Sync";
    drawTextCentered(TOP_WIDTH * 0.5f, 185.0f, FONT_CAPTION, AERO_TEXT_SECOND, stateStr);
    drawTextRight(378.0f, 185.0f, FONT_CAPTION, AERO_TEXT_PRIMARY, formatTime(dur));

    // 5. Compact Aero Glass Hardware Hint Footer (400x24) with authentic 3DS Rodin button glyphs
    drawAeroSprite(aero_top_footer_bar_idx, 0.0f, 216.0f, 0.20f, TOP_WIDTH, 24.0f);
    C2D_DrawRectSolid(0.0f, 216.0f, 0.21f, TOP_WIDTH, 24.0f, AERO_FROST_BACKING);
    std::string hint = std::string(GLYPH_Y) + (state.showLyrics ? " Now Playing  " : " Lyrics  ") +
                       GLYPH_A + " Play  " +
                       GLYPH_L + "/" + GLYPH_R + " Skip  " +
                       "SEL Pocket";
    drawTextCentered(TOP_WIDTH * 0.5f, 221.0f, FONT_CAPTION, AERO_TEXT_PRIMARY, hint);
}

void Renderer::renderBottomScreenAero(const RenderState& state) {
    // 0. Selected Win Vista Bottom Backdrop (320x240)
    ensureAeroWallpaper(state.settings.wallpaper);
    drawAeroBgSprite(1, 0.0f, 0.0f, 0.10f, BOT_WIDTH, BOT_HEIGHT);
    if (!m_aeroBgSheet) {
        C2D_DrawRectSolid(0.0f, 0.0f, 0.11f, BOT_WIDTH, BOT_HEIGHT, C2D_Color32(0xB9, 0xD4, 0xE8, 0xFF));
    }

    // 1. Glossy Tab Bar (320x30) — All 6 direct touch tabs (WM6 2007 ergonomics)
    drawAeroSprite(aero_bot_tab_bar_idx, 0.0f, 0.0f, 0.20f, BOT_WIDTH, AERO_TAB_H);
    static constexpr const char* kAeroTabs[6] = {"Queue", "Home", "Library", "SD", "Search", "Config"};
    int activeIdx = static_cast<int>(state.activeTab);
    for (int i = 0; i < 6; ++i) {
        bool active = (i == activeIdx);
        float tx = 2.0f + i * 53.0f;
        drawAeroSprite(active ? aero_tab_active_idx : aero_tab_inactive_idx,
                       tx, 1.0f, 0.26f, 51.0f, 28.0f);
        // Solid backing ABOVE the (opaque, seam-gradient) sprite so glyph
        // contrast is uniform across the whole label band.
        C2D_DrawRectSolid(tx, 1.0f, 0.27f, 51.0f, 28.0f,
                          active ? C2D_Color32(0xBF, 0xE3, 0xF7, 0xFF)
                                 : C2D_Color32(0xE8, 0xF1, 0xF8, 0xFF));
        if (active) {
            drawTextCentered(tx + 25.5f, 8.5f, FONT_MICRO, AERO_TEXT_PRIMARY, kAeroTabs[i]);
        } else {
            drawTextCentered(tx + 25.5f, 8.5f, FONT_MICRO, AERO_TEXT_SECOND, kAeroTabs[i]);
        }
    }

    // 2. Frosted-White Content Pane (314x164 with drop shadow + high-readability frost backing)
    drawAeroSprite(aero_bot_list_pane_shadow_idx, 3.0f, 32.0f, 0.20f, 314.0f, 164.0f);
    C2D_DrawRectSolid(8.0f, 36.0f, 0.22f, 304.0f, 154.0f, AERO_FROST_BACKING);

    int safeScroll = std::max(0, state.scrollOffset);
    int totalItems = 0;
    int visRows = AERO_VIS_ROWS;
    float scrollTrackY = 38.0f;
    float scrollTrackH = 146.0f;

    auto drawAeroRow = [&](float ry, bool sel) {
        if (sel) {
            drawAeroSprite(aero_row_selected_idx, 10.0f, ry, 0.28f, 282.0f, AERO_ROW_H - 2.0f);
        } else {
            C2D_DrawRectSolid(12.0f, ry + AERO_ROW_H - 2.0f, 0.25f, 278.0f, 1.0f, AERO_ROW_DIVIDER);
        }
    };

    if (state.activeTab == PivotTab::Settings) {
        struct SettingRow {
            const char* label;
            std::string sub;
            std::string value;
            bool isToggle;
            bool on;
        };
        const char* repeatStr = (state.settings.repeat == RepeatMode::Off) ? "OFF"
                              : (state.settings.repeat == RepeatMode::All) ? "ALL" : "ONE";
        bool hasProxy = !state.settings.proxyUrl.empty();
        SettingRow rows[12] = {
            {"UI Theme", "Win Vista / Metro", "VISTA", false, true},
            {"Wallpaper", "Aurora / Asadal", wallpaperNameFor(state.settings.wallpaper), false, true},
            {"Google Auth", state.signedIn ? "Press A to sign out" : "Press A for Wi-Fi Setup",
             state.signedIn ? "SIGN OUT" : "SIGN IN", false, state.signedIn},
            {"Stream Proxy", hasProxy ? fitText(state.settings.proxyUrl, FONT_MICRO, 140.0f) : "Press A to set via Wi-Fi",
             hasProxy ? "SET" : "OFF", false, hasProxy},
            {"AuthUser Idx", "Brand / 2nd Google acct", std::to_string(state.settings.authUser), false, state.settings.authUser > 0},
            {"Pocket Mode", "Play with lid closed", state.settings.pocketModeEnabled ? "ON" : "OFF", true, state.settings.pocketModeEnabled},
            {"Pocket L/R", "Shoulder skip in pocket", state.settings.pocketShoulderSkip ? "ON" : "OFF", true, state.settings.pocketShoulderSkip},
            {"Offline Only", "Skip Wi-Fi calls", state.settings.offlineOnly ? "ON" : "OFF", true, state.settings.offlineOnly},
            {"Shuffle", "Randomize queue", state.settings.shuffle ? "ON" : "OFF", true, state.settings.shuffle},
            {"Repeat", "Off / All / One", repeatStr, false, state.settings.repeat != RepeatMode::Off},
            {"Metro Accent", "Metro highlight color", accentNameForIndex(state.settings.accentIndex), false, true},
            {"Clear Cache", "YTM-3DS v1.1.0", state.cacheSizeLabel.empty() ? "CLEAR" : fitText(state.cacheSizeLabel, FONT_MICRO, 110.0f), false, false}
        };
        totalItems = 12;

        for (int i = 0; i < AERO_VIS_ROWS; ++i) {
            int idx = safeScroll + i;
            if (idx < 0 || idx >= totalItems) break;
            float ry = AERO_LIST_TOP + i * AERO_ROW_H;
            bool sel = (idx == state.selectedIndex);
            drawAeroRow(ry, sel);

            size_t icoIdx = rows[idx].isToggle
                ? (rows[idx].on ? aero_ico_check_on_idx : aero_ico_check_off_idx)
                : aero_ico_folder_idx;
            drawAeroSprite(icoIdx, 16.0f, ry + 9.0f, 0.34f, 16.0f, 16.0f);

            drawText(38.0f, ry + 3.0f, FONT_SUBTITLE, AERO_TEXT_PRIMARY, rows[idx].label);
            drawText(38.0f, ry + 19.0f, FONT_MICRO, AERO_TEXT_MUTED, rows[idx].sub);
            drawTextRight(286.0f, ry + 10.0f, FONT_MICRO,
                          rows[idx].on ? AERO_ACCENT_GREEN : AERO_TEXT_MUTED,
                          rows[idx].value);
        }
    } else if (state.activeTab == PivotTab::Library && !state.inPlaylistDetail) {
        if (state.loginPortalActive) {
            C2D_DrawCircleSolid(25.0f, 53.0f, 0.33f, 13.0f, C2D_Color32(0x08, 0x18, 0x28, 0xB0));
            drawAeroSprite(aero_ico_wifi_idx, 16.0f, 44.0f, 0.34f, 18.0f, 18.0f);
            drawText(40.0f, 44.0f, FONT_ROW_TITLE, AERO_TEXT_PRIMARY, "Wi-Fi Setup Ready");
            drawText(16.0f, 70.0f, FONT_CAPTION, AERO_TEXT_SECOND, "1. Open on phone or PC (same Wi-Fi):");
            C2D_DrawRectSolid(12.0f, 88.0f, 0.28f, 296.0f, 24.0f, C2D_Color32(0xFF, 0xFF, 0xFF, 0xE6));
            float urlScale = FONT_ROW_TITLE;
            std::string fullUrl = fitTextFull(state.loginPortalUrl, FONT_ROW_TITLE, 288.0f, urlScale);
            bool portalExpired = state.loginPortalRemainingSec <= 0.0;
            drawTextCentered(160.0f, 92.0f, urlScale,
                             portalExpired ? AERO_TEXT_MUTED : AERO_ACCENT_BLUE, fullUrl);
            float pinScale = FONT_TITLE_LG;
            std::string pinText = fitTextFull("PIN " + state.loginPortalPin, FONT_TITLE_LG, 288.0f, pinScale);
            drawTextCentered(160.0f, 118.0f, pinScale,
                             portalExpired ? AERO_TEXT_MUTED : AERO_ACCENT_GREEN, pinText);
            drawText(16.0f, 140.0f, FONT_CAPTION, AERO_TEXT_SECOND, "2. Enter the PIN on your phone / PC.");
            {
                std::string cancelText = std::string("Press ") + GLYPH_B + " to cancel";
                if (state.loginPortalRemainingSec > 0.0) {
                    int rem = static_cast<int>(state.loginPortalRemainingSec);
                    char remBuf[24];
                    snprintf(remBuf, sizeof(remBuf), " (%d:%02d left)", rem / 60, rem % 60);
                    cancelText += remBuf;
                } else {
                    cancelText += " (expired)";
                }
                drawText(16.0f, 158.0f, FONT_CAPTION, AERO_TEXT_MUTED, cancelText);
            }
        } else if (!state.signedIn) {
            C2D_DrawCircleSolid(25.0f, 53.0f, 0.33f, 13.0f, C2D_Color32(0x08, 0x18, 0x28, 0xB0));
            drawAeroSprite(aero_ico_wifi_idx, 16.0f, 44.0f, 0.34f, 18.0f, 18.0f);
            drawText(40.0f, 44.0f, FONT_ROW_TITLE, AERO_TEXT_PRIMARY, "Sign In to YouTube Music");
            drawText(16.0f, 72.0f, FONT_SUBTITLE, AERO_ACCENT_BLUE,
                     std::string("Tap or press ") + GLYPH_A + " for Wi-Fi Setup");
            drawText(16.0f, 96.0f, FONT_CAPTION, AERO_TEXT_SECOND, "Configure Proxy & cookies from browser.");
            drawText(16.0f, 114.0f, FONT_CAPTION, AERO_TEXT_MUTED, "No SD card removal needed.");
            drawText(16.0f, 142.0f, FONT_MICRO, AERO_TEXT_MUTED,
                     std::string("Or press ") + GLYPH_X + " to reload SD cookies.txt");
        } else {
            const auto* playlists = state.visiblePlaylists;
            totalItems = playlists ? static_cast<int>(playlists->size()) : 0;
            if (totalItems == 0) {
                drawTextCentered(152.0f, 96.0f, FONT_SUBTITLE, AERO_TEXT_MUTED,
                                 state.busy ? std::string("Loading playlists...")
                                            : std::string("Press ") + GLYPH_A + " to load playlists");
            } else {
                for (int i = 0; i < AERO_VIS_ROWS; ++i) {
                    int idx = safeScroll + i;
                    if (idx < 0 || idx >= totalItems) break;
                    const Playlist& pl = (*playlists)[idx];
                    float ry = AERO_LIST_TOP + i * AERO_ROW_H;
                    bool sel = (idx == state.selectedIndex);
                    drawAeroRow(ry, sel);

                    drawAeroSprite(aero_ico_folder_idx, 16.0f, ry + 9.0f, 0.34f, 16.0f, 16.0f);
                    drawText(38.0f, ry + 3.0f, FONT_ROW_TITLE, AERO_TEXT_PRIMARY, fitText(pl.title, FONT_ROW_TITLE, 200.0f));
                    drawText(38.0f, ry + 19.0f, FONT_MICRO, AERO_TEXT_MUTED,
                             fitText(pl.subtitle.empty() ? "Playlist" : pl.subtitle, FONT_MICRO, 200.0f));
                    drawTextRight(286.0f, ry + 10.0f, FONT_MICRO, AERO_ACCENT_BLUE,
                                  std::string(GLYPH_X) + " DL");
                }
            }
        }
    } else {
        float listStartY = AERO_LIST_TOP;
        if (state.activeTab == PivotTab::Search) {
            drawAeroSprite(aero_search_box_idx, 12.0f, 38.0f, 0.30f, 282.0f, 30.0f);
            drawAeroSprite(aero_ico_search_idx, 18.0f, 44.0f, 0.34f, 14.0f, 14.0f);
            std::string boxText = state.searchQuery.empty()
                ? (std::string("Tap or ") + GLYPH_X + " to search...")
                : ("Search: " + fitText(state.searchQuery, FONT_CAPTION, 200.0f));
            drawText(37.0f, 43.0f, FONT_CAPTION,
                     state.searchQuery.empty() ? AERO_TEXT_MUTED : AERO_TEXT_PRIMARY, boxText);
            listStartY = AERO_LIST_SUB_Y;
            visRows = AERO_SUB_ROWS;
            scrollTrackY = AERO_LIST_SUB_Y;
            scrollTrackH = 114.0f;
        } else if (state.activeTab == PivotTab::Library && state.inPlaylistDetail) {
            drawAeroSprite(aero_row_selected_idx, 12.0f, 38.0f, 0.30f, 282.0f, 26.0f);
            drawAeroSprite(aero_ico_folder_idx, 18.0f, 44.0f, 0.34f, 14.0f, 14.0f);
            drawText(37.0f, 43.0f, FONT_CAPTION, AERO_ACCENT_BLUE,
                     "← " + fitText(state.openPlaylistTitle, FONT_CAPTION, 180.0f));
            drawTextRight(286.0f, 44.0f, FONT_MICRO, AERO_TEXT_MUTED, std::string(GLYPH_B) + " Back");
            listStartY = AERO_LIST_SUB_Y;
            visRows = AERO_SUB_ROWS;
            scrollTrackY = AERO_LIST_SUB_Y;
            scrollTrackH = 114.0f;
        }

        const auto* tracks = state.visibleTracks;
        totalItems = tracks ? static_cast<int>(tracks->size()) : 0;
        if (totalItems == 0 && state.busy) {
            drawTextCentered(152.0f, listStartY + 34.0f, FONT_CAPTION, AERO_TEXT_MUTED, "Loading...");
        } else if (totalItems == 0) {
            const char* emptyMsg = (state.activeTab == PivotTab::SdCard)
                ? "No audio in /3ds/ytm-3ds/music/"
                : (state.activeTab == PivotTab::Search)
                    ? "Tap search box or press X"
                    : (state.activeTab == PivotTab::Home)
                        ? "Press A to load Home Feed"
                        : (state.activeTab == PivotTab::Library)
                            ? "Playlist is empty"
                            : "Queue is empty - pick a song";
            drawTextCentered(152.0f, listStartY + 34.0f, FONT_CAPTION, AERO_TEXT_MUTED, emptyMsg);
        } else {
            for (int i = 0; i < visRows; ++i) {
                int idx = safeScroll + i;
                if (idx < 0 || idx >= totalItems) break;
                const Track& item = (*tracks)[idx];
                float ry = listStartY + i * AERO_ROW_H;
                bool sel = (idx == state.selectedIndex);
                bool isNow = state.hasTrack && state.currentTrack && (item.id == state.currentTrack->id);
                drawAeroRow(ry, sel);

                drawAeroSprite(item.source == TrackSource::LocalSD ? aero_ico_sd_idx : aero_ico_note_idx,
                               16.0f, ry + 9.0f, 0.34f, 16.0f, 16.0f);

                std::string titleStr = (isNow && state.playing && !state.paused ? "▶ " : "") + item.title;
                drawText(38.0f, ry + 3.0f, FONT_ROW_TITLE,
                         isNow ? AERO_ACCENT_BLUE : AERO_TEXT_PRIMARY,
                         fitText(titleStr, FONT_ROW_TITLE, 200.0f));
                drawText(38.0f, ry + 19.0f, FONT_MICRO, AERO_TEXT_MUTED,
                         fitText(item.artist + " • " + formatBadge(item), FONT_MICRO, 200.0f));

                std::string durStr = (item.durationSec > 0.0) ? formatTime(item.durationSec)
                                                              : (item.cached ? "SD" : "NET");
                drawTextRight(286.0f, ry + 10.0f, FONT_MICRO, AERO_TEXT_SECOND, durStr);
            }
        }
    }

    // 3. Authentic Rendered Aero Scrollbar seated inside frosted pane
    // (hidden when everything fits, so static screens show a clean pane)
    if (totalItems > visRows) {
        drawAeroSprite(aero_aero_scrollbar_track_idx, 294.0f, scrollTrackY, 0.30f, 16.0f, scrollTrackH);
        float thumbH = std::max(24.0f, (static_cast<float>(visRows) / static_cast<float>(totalItems)) * (scrollTrackH - 4.0f));
        int maxOff = std::max(1, totalItems - visRows);
        float travel = std::max(0.0f, (scrollTrackH - 4.0f) - thumbH);
        float thumbY = scrollTrackY + 2.0f + (static_cast<float>(std::min(safeScroll, maxOff)) / static_cast<float>(maxOff)) * travel;
        C2D_DrawRectSolid(294.0f, thumbY, 0.33f, 16.0f, thumbH, C2D_Color32(0x10, 0x32, 0x52, 0xFF));
        drawAeroSprite(aero_aero_scrollbar_thumb_idx, 296.0f, thumbY, 0.34f, 12.0f, thumbH);
    }

    // 4. Compact Aero Glass Transport Bar (320x44) with POV-Ray 3D Glass Orbs
    float barTop = BOT_HEIGHT - BOT_APPBAR_H;
    float cy = barTop + BOT_APPBAR_H * 0.5f;
    drawAeroSprite(aero_bot_transport_bar_idx, 0.0f, barTop, 0.25f, BOT_WIDTH, BOT_APPBAR_H);

    drawAeroSpriteCentered(aero_btn_prev_idx, 52.0f, cy, 0.55f, 38.0f);
    // Primary glowing WMP 11/12 Play/Pause orb protruding 2px proud of the command bar!
    drawAeroSpriteCentered((state.playing && !state.paused) ? aero_btn_pause_idx : aero_btn_play_idx,
                           128.0f, cy - 2.0f, 0.60f, 44.0f);
    drawAeroSpriteCentered(aero_btn_next_idx, 204.0f, cy, 0.55f, 38.0f);
    drawAeroSpriteCentered(state.sleepTimerActive ? aero_btn_sleep_on_idx : aero_btn_sleep_idx,
                           274.0f, cy, 0.55f, 38.0f);

    // Dark glyph overlays: the orb pictograms are pale on pale (low
    // luminance contrast), so redraw transport glyphs in deep navy.
    {
        const u32 glyphDark = C2D_Color32(0x08, 0x18, 0x28, 0xFF);
        // Previous: two left-pointing triangles
        C2D_DrawTriangle(58.0f, cy - 8.0f, glyphDark, 58.0f, cy + 8.0f, glyphDark, 46.0f, cy, glyphDark, 0.62f);
        C2D_DrawTriangle(48.0f, cy - 8.0f, glyphDark, 48.0f, cy + 8.0f, glyphDark, 36.0f, cy, glyphDark, 0.62f);
        // Next: two right-pointing triangles
        C2D_DrawTriangle(194.0f, cy - 8.0f, glyphDark, 194.0f, cy + 8.0f, glyphDark, 206.0f, cy, glyphDark, 0.62f);
        C2D_DrawTriangle(204.0f, cy - 8.0f, glyphDark, 204.0f, cy + 8.0f, glyphDark, 216.0f, cy, glyphDark, 0.62f);
        // Play / Pause orb (center y is cy-2, matching the sprite)
        if (state.playing && !state.paused) {
            C2D_DrawRectSolid(122.0f, cy - 11.0f, 0.62f, 5.0f, 18.0f, glyphDark);
            C2D_DrawRectSolid(130.0f, cy - 11.0f, 0.62f, 5.0f, 18.0f, glyphDark);
        } else {
            C2D_DrawTriangle(121.0f, cy - 11.0f, glyphDark, 121.0f, cy + 7.0f, glyphDark, 137.0f, cy - 2.0f, glyphDark, 0.62f);
        }
        // Sleep: dark disc with Z (white when timer active, steel when not)
        C2D_DrawCircleSolid(274.0f, cy, 0.62f, 11.0f, glyphDark);
        if (state.sleepTimerActive) {
            drawCircleOutline(274.0f, cy, 13.5f, 2.0f, AERO_ACCENT_GREEN, glyphDark);
        }
        drawTextCentered(274.0f, cy - 7.0f, FONT_SUBTITLE,
                         state.sleepTimerActive ? C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF)
                                                : C2D_Color32(0x9F, 0xB6, 0xC9, 0xFF),
                         "Z");
    }
}

// ============================================================================
// LEGACY WINDOWS PHONE 7 / METRO THEME (Preserved as optional Settings toggle)
// ============================================================================
void Renderer::renderTopScreen(const RenderState& state, u32 accent, u32 accentText) {
    drawText(14.0f, 7.0f, FONT_CAPTION, accentText, "YTM-3DS");

    time_t now = time(nullptr);
    struct tm ltBuf{};
    char clockBuf[16] = "00:00";
    if (localtime_r(&now, &ltBuf)) {
        snprintf(clockBuf, sizeof(clockBuf), "%02d:%02d", ltBuf.tm_hour, ltBuf.tm_min);
    }

    int batPct = std::min(100, std::max(0, state.batteryPercent));
    char statusRight[80];
    snprintf(statusRight, sizeof(statusRight), "%s%s  %s%s  %d%%%s  %s",
             state.signedIn ? "ACCT  " : "",
             state.settings.pocketModeEnabled ? "POCKET" : "",
             state.settings.offlineOnly ? "SD-ONLY" : (state.wifiConnected ? "WI-FI" : "NO NET"),
             (!state.settings.proxyUrl.empty() && state.wifiConnected && !state.settings.offlineOnly) ? "  PROXY" : "",
             batPct,
             state.charging ? "+" : "",
             clockBuf);
    drawTextRight(TOP_WIDTH - 14.0f, 7.0f, FONT_CAPTION, COLOR_TEXT_MUTED, statusRight);
    if (state.busy && !state.hasTrack) {
        drawText(14.0f, 26.0f, FONT_CAPTION, COLOR_WARNING, "Loading...");
    } else if (state.busy && state.hasTrack && !state.playing) {
        drawText(14.0f, 26.0f, FONT_CAPTION, COLOR_WARNING, "Buffering...");
    } else if (state.hasTrack && state.paused && !state.playing) {
        drawText(14.0f, 26.0f, FONT_CAPTION, COLOR_TEXT_SECOND, "Paused");
    }

    if (!state.hasTrack || !state.currentTrack) {
        C2D_DrawRectSolid(16.0f, 52.0f, 0.3f, 4.0f, 108.0f, accent);
        drawText(28.0f, 50.0f, FONT_TITLE_LG, COLOR_TEXT_PRIMARY, "ready to play");
        drawText(28.0f, 82.0f, FONT_SUBTITLE, COLOR_TEXT_SECOND, "Drop MP3 / Opus / WAV files in:");
        drawText(28.0f, 102.0f, FONT_SUBTITLE, accentText, "sdmc:/3ds/ytm-3ds/music/");
        drawText(28.0f, 120.0f, FONT_SUBTITLE, COLOR_TEXT_MUTED, "Or open Search / Library to stream");
        drawText(28.0f, 138.0f, FONT_SUBTITLE, COLOR_TEXT_MUTED, "YouTube Music.");
        if (state.statusBanner.empty()) {
            drawText(28.0f, 158.0f, FONT_CAPTION, COLOR_TEXT_MUTED,
                     fitText("Close your 2DS XL lid anytime while playing for pocket MP3 mode.", FONT_CAPTION, 360.0f));
        }
    } else if (state.showLyrics) {
        drawText(16.0f, 36.0f, FONT_CAPTION, COLOR_TEXT_MUTED,
                  "LYRICS  —  " + fitText(state.currentTrack->title, FONT_CAPTION, 300.0f));
        if (!state.currentLyrics || state.currentLyrics->empty()) {
            C2D_DrawRectSolid(16.0f, 92.0f, 0.3f, 3.0f, 46.0f, accent);
            drawText(28.0f, 94.0f, FONT_ROW_TITLE, COLOR_TEXT_SECOND, "No synced lyrics found");
            drawText(28.0f, 116.0f, FONT_CAPTION, COLOR_TEXT_MUTED, "Place a matching .lrc file on SD");
            drawText(28.0f, 134.0f, FONT_CAPTION, COLOR_TEXT_MUTED, "or connect to Wi-Fi for LRCLib.");
        } else {
            const auto& lyrics = *state.currentLyrics;
            int activeIdx = 0;
            for (size_t i = 0; i < lyrics.size(); ++i) {
                if (lyrics[i].timeSec <= state.elapsedSec + 0.15) activeIdx = static_cast<int>(i);
                else break;
            }
            float yPositions[4] = {56.0f, 84.0f, 120.0f, 148.0f};
            int startLine = activeIdx - 1;
            for (int slot = 0; slot < 4; ++slot) {
                int idx = startLine + slot;
                if (idx < 0 || idx >= static_cast<int>(lyrics.size())) continue;
                bool isCurrent = (idx == activeIdx);
                if (isCurrent) {
                    C2D_DrawRectSolid(16.0f, yPositions[slot] + 1.0f, 0.35f, 3.0f, 20.0f, accent);
                    drawText(26.0f, yPositions[slot], FONT_LYRIC_NOW, COLOR_TEXT_PRIMARY,
                              fitText(lyrics[idx].text, FONT_LYRIC_NOW, 360.0f));
                } else {
                    drawText(26.0f, yPositions[slot], FONT_SUBTITLE, COLOR_TEXT_MUTED,
                              fitText(lyrics[idx].text, FONT_SUBTITLE, 360.0f));
                }
            }
        }
    } else {
        const Track& tr = *state.currentTrack;
        float tileX = 16.0f, tileY = 46.0f, tileS = 104.0f;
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
            C2D_DrawRectSolid(tileX, tileY, 0.32f, tileS, tileS, hashTileColor(tr.title + tr.artist));
            C2D_DrawRectSolid(tileX, tileY + tileS - 6.0f, 0.36f, tileS, 6.0f, accent);
            drawText(tileX + 10.0f, tileY + tileS - 36.0f, 0.78f, C2D_Color32(0xFF, 0xFF, 0xFF, 0xF0),
                     buildMonogram(tr.title));
        }

        float metaX = 134.0f;
        std::string npHeader = "NOW PLAYING";
        if (state.settings.shuffle) npHeader += "  •  SHUF";
        if (state.settings.repeat == RepeatMode::One) npHeader += "  •  REP 1";
        else if (state.settings.repeat == RepeatMode::All) npHeader += "  •  REP";
        drawText(metaX, 44.0f, FONT_CAPTION, COLOR_TEXT_MUTED, npHeader);
        drawText(metaX, 60.0f, FONT_TITLE_LG, COLOR_TEXT_PRIMARY, fitText(tr.title, FONT_TITLE_LG, 254.0f));
        drawText(metaX, 88.0f, FONT_ROW_TITLE, COLOR_TEXT_SECOND, fitText(tr.artist, FONT_ROW_TITLE, 254.0f));
        drawText(metaX, 108.0f, FONT_CAPTION, COLOR_TEXT_MUTED, fitText(tr.album, FONT_CAPTION, 250.0f));

        float visX = metaX, visBaseY = 148.0f;
        for (int b = 0; b < AudioPlayer::kVisBands; ++b) {
            float rawLvl = (state.playing && !state.paused) ? state.visLevels[b] : 0.12f;
            float lvl = std::isfinite(rawLvl) ? std::min(1.0f, std::max(0.0f, rawLvl)) : 0.12f;
            float h = std::max(3.0f, lvl * 20.0f);
            C2D_DrawRectSolid(visX + b * 7.0f, visBaseY - h, 0.35f, 4.0f, h, accent);
        }
        drawText(visX + AudioPlayer::kVisBands * 7.0f + 10.0f, visBaseY - 13.0f, FONT_CAPTION,
                 COLOR_TEXT_MUTED, formatBadge(tr));
    }

    if (!state.statusBanner.empty()) {
        C2D_DrawRectSolid(14.0f, 162.0f, 0.42f, TOP_WIDTH - 28.0f, 20.0f,
                          state.bannerIsError ? COLOR_ERROR : COLOR_SURFACE_HI);
        C2D_DrawRectSolid(14.0f, 162.0f, 0.45f, 3.0f, 20.0f, state.bannerIsError ? COLOR_ERROR : accent);
        drawText(22.0f, 165.0f, FONT_CAPTION, COLOR_TEXT_PRIMARY,
                 (state.bannerIsError ? "! " : "") + fitText(state.statusBanner, FONT_CAPTION, 352.0f));
    }

    double trackDur = state.currentTrack ? state.currentTrack->durationSec : 0.0;
    double dur = (std::isfinite(state.durationSec) && state.durationSec > 0.0) ? state.durationSec : trackDur;
    float pct = 0.0f;
    if (std::isfinite(dur) && dur > 0.0 && std::isfinite(state.elapsedSec)) {
        pct = static_cast<float>(std::min(1.0, std::max(0.0, state.elapsedSec / dur)));
    }
    C2D_DrawRectSolid(16.0f, 204.0f, 0.3f, TOP_WIDTH - 32.0f, 3.0f, COLOR_TRACK_BG);
    if (pct > 0.0f) {
        C2D_DrawRectSolid(16.0f, 204.0f, 0.35f, (TOP_WIDTH - 32.0f) * pct, 3.0f, accent);
    }

    drawText(16.0f, 212.0f, FONT_CAPTION, COLOR_TEXT_SECOND, formatTime(state.elapsedSec));
    std::string hint = std::string(GLYPH_Y) + (state.showLyrics ? " art   " : " lyrics   ") +
                       GLYPH_L + "/" + GLYPH_R + " skip   SEL screen";
    drawTextCentered(TOP_WIDTH * 0.5f, 212.0f, FONT_CAPTION, COLOR_TEXT_MUTED, hint);
    drawTextRight(TOP_WIDTH - 16.0f, 212.0f, FONT_CAPTION, COLOR_TEXT_SECOND, formatTime(dur));
}

void Renderer::drawMetroScrollbar(float topY, int total, int rowsShown, int safeScroll, u32 accent) {
    if (total <= rowsShown) return;
    float trackH = (BOT_HEIGHT - BOT_APPBAR_H - 6.0f) - topY;
    if (trackH <= 20.0f) return;
    float thumbH = std::max(20.0f, (static_cast<float>(rowsShown) / static_cast<float>(total)) * trackH);
    int maxOff = std::max(1, total - rowsShown);
    float travel = std::max(0.0f, trackH - thumbH);
    float thumbY = topY + (static_cast<float>(std::min(safeScroll, maxOff)) /
                           static_cast<float>(maxOff)) * travel;
    C2D_DrawRectSolid(BOT_WIDTH - 16.0f, topY, 0.28f, 10.0f, trackH, COLOR_TRACK_BG);
    C2D_DrawRectSolid(BOT_WIDTH - 16.0f, thumbY, 0.32f, 10.0f, thumbH, accent);
}

void Renderer::renderBottomScreen(const RenderState& state, u32 accent, u32 accentText) {
    static constexpr const char* kTabLabels[6] = {"queue", "home", "library", "sd", "search", "config"};
    int activeIdx = static_cast<int>(state.activeTab);
    for (int slot = 0; slot < 6; ++slot) {
        int idx = slot; // fixed tab order: slots never move under the stylus
        bool isActive = (slot == activeIdx);
        float scale = isActive ? 0.44f : 0.38f;
        float tx = 8.0f + slot * 52.0f;
        drawText(tx, isActive ? 5.0f : 8.0f, scale,
                 isActive ? COLOR_TEXT_PRIMARY : COLOR_TEXT_SECOND, kTabLabels[idx]);
        if (isActive) {
            C2D_DrawRectSolid(tx, BOT_PIVOT_H - 2.0f, 0.35f, 48.0f, 2.0f, accent);
        }
    }
    C2D_DrawRectSolid(0.0f, BOT_PIVOT_H, 0.3f, BOT_WIDTH, 1.0f, COLOR_DIVIDER);

    float bodyY = BOT_PIVOT_H + 4.0f;
    int safeScroll = std::max(0, state.scrollOffset);

    auto drawRowBg = [&](float ry, bool sel, bool isNow) {
        if (sel) {
            C2D_DrawRectSolid(0.0f, ry, 0.25f, BOT_WIDTH, ROW_HEIGHT - 2.0f, COLOR_SURFACE);
            C2D_DrawRectSolid(0.0f, ry, 0.35f, 3.0f, ROW_HEIGHT - 2.0f, accent);
        } else if (isNow) {
            C2D_DrawRectSolid(0.0f, ry, 0.35f, 3.0f, ROW_HEIGHT - 2.0f, COLOR_TEXT_MUTED);
        }
    };

    if (state.activeTab == PivotTab::Settings) {
        struct SettingRow { const char* label; std::string value; bool on; };
        const char* repeatStr = (state.settings.repeat == RepeatMode::Off) ? "OFF"
                              : (state.settings.repeat == RepeatMode::All) ? "ALL" : "ONE";
        bool hasProxy = !state.settings.proxyUrl.empty();
        SettingRow rows[12] = {
            {"UI Theme", "METRO", true},
            {"Win Vista Wallpaper", wallpaperNameFor(state.settings.wallpaper), true},
            {"Google Auth", state.signedIn ? "SIGN OUT" : "SIGN IN", state.signedIn},
            {"Stream Proxy", hasProxy ? "SET" : "OFF", hasProxy},
            {"AuthUser Index", std::to_string(state.settings.authUser), state.settings.authUser > 0},
            {"Pocket Mode (Lid-Closed Play)", state.settings.pocketModeEnabled ? "ON" : "OFF", state.settings.pocketModeEnabled},
            {"Pocket L/R Track Skip", state.settings.pocketShoulderSkip ? "ON" : "OFF", state.settings.pocketShoulderSkip},
            {"Offline SD-Only Mode", state.settings.offlineOnly ? "ON" : "OFF", state.settings.offlineOnly},
            {"Shuffle Queue", state.settings.shuffle ? "ON" : "OFF", state.settings.shuffle},
            {"Repeat Mode", repeatStr, state.settings.repeat != RepeatMode::Off},
            {"Metro Accent Color", accentNameForIndex(state.settings.accentIndex), true},
            {"Clear Cache (v1.1.0)", state.cacheSizeLabel.empty() ? "CLEAR" : fitText(state.cacheSizeLabel, FONT_MICRO, 84.0f), false}
        };
        for (int i = 0; i < VISIBLE_ROWS; ++i) {
            int idx = safeScroll + i;
            if (idx < 0 || idx >= 12) break;
            float ry = bodyY + i * ROW_HEIGHT;
            bool sel = (idx == state.selectedIndex);
            drawRowBg(ry, sel, false);
            drawText(14.0f, ry + 10.0f, FONT_SUBTITLE, sel ? COLOR_TEXT_PRIMARY : COLOR_TEXT_SECOND, rows[idx].label);
            float pillX = BOT_WIDTH - 100.0f;
            u32 pillBg = rows[idx].on ? accent : COLOR_TRACK_BG;
            C2D_DrawRectSolid(pillX, ry + 9.0f, 0.3f, 88.0f, 18.0f, pillBg);
            drawTextCentered(pillX + 44.0f, ry + 11.0f, FONT_MICRO,
                             rows[idx].on ? readableTextOn(pillBg) : COLOR_TEXT_PRIMARY, rows[idx].value);
        }
        drawMetroScrollbar(bodyY, 12, VISIBLE_ROWS, safeScroll, accent);
    } else if (state.activeTab == PivotTab::Library && !state.inPlaylistDetail) {
        if (state.loginPortalActive) {
            C2D_DrawRectSolid(12.0f, bodyY + 6.0f, 0.3f, 3.0f, 128.0f, accent);
            drawText(22.0f, bodyY + 6.0f, FONT_ROW_TITLE, COLOR_TEXT_PRIMARY, "Wi-Fi Setup Ready");
            drawText(22.0f, bodyY + 30.0f, FONT_CAPTION, COLOR_TEXT_SECOND, "1. Open on phone or PC:");
            C2D_DrawRectSolid(18.0f, bodyY + 48.0f, 0.28f, BOT_WIDTH - 36.0f, 24.0f, COLOR_SURFACE_HI);
            float urlScale = FONT_ROW_TITLE;
            std::string fullUrl = fitTextFull(state.loginPortalUrl, FONT_ROW_TITLE, BOT_WIDTH - 48.0f, urlScale);
            bool portalExpired = state.loginPortalRemainingSec <= 0.0;
            drawTextCentered(BOT_WIDTH * 0.5f, bodyY + 52.0f, urlScale,
                             portalExpired ? COLOR_TEXT_MUTED : COLOR_TEXT_PRIMARY, fullUrl);
            float pinScale = FONT_TITLE_LG;
            std::string pinText = fitTextFull("PIN " + state.loginPortalPin, FONT_TITLE_LG,
                                              BOT_WIDTH - 48.0f, pinScale);
            drawTextCentered(BOT_WIDTH * 0.5f, bodyY + 80.0f, pinScale,
                             portalExpired ? COLOR_TEXT_MUTED : COLOR_SUCCESS, pinText);
            drawText(22.0f, bodyY + 104.0f, FONT_CAPTION, COLOR_TEXT_SECOND, "2. Enter the PIN on your phone / PC.");
            {
                std::string cancelText = std::string("Press ") + GLYPH_B + " to cancel";
                if (state.loginPortalRemainingSec > 0.0) {
                    int rem = static_cast<int>(state.loginPortalRemainingSec);
                    char remBuf[24];
                    snprintf(remBuf, sizeof(remBuf), " (%d:%02d left)", rem / 60, rem % 60);
                    cancelText += remBuf;
                } else {
                    cancelText += " (expired)";
                }
                drawText(22.0f, bodyY + 122.0f, FONT_CAPTION, COLOR_TEXT_MUTED, cancelText);
            }
        } else if (!state.signedIn) {
            C2D_DrawRectSolid(12.0f, bodyY + 6.0f, 0.3f, 3.0f, 128.0f, accent);
            drawText(22.0f, bodyY + 6.0f, FONT_ROW_TITLE, COLOR_TEXT_PRIMARY, "Sign In to YouTube Music");
            drawText(22.0f, bodyY + 32.0f, FONT_SUBTITLE, accentText,
                     std::string("Tap or press ") + GLYPH_A + " for Wi-Fi Setup");
            drawText(22.0f, bodyY + 58.0f, FONT_CAPTION, COLOR_TEXT_SECOND, "Configure Proxy & cookies from browser.");
            drawText(22.0f, bodyY + 78.0f, FONT_CAPTION, COLOR_TEXT_MUTED, "No SD card removal needed.");
            drawText(22.0f, bodyY + 106.0f, FONT_MICRO, COLOR_TEXT_MUTED,
                     std::string("Or press ") + GLYPH_X + " to reload SD cookies.txt");
        } else {
            const auto* playlists = state.visiblePlaylists;
            if (!playlists || playlists->empty()) {
                drawText(14.0f, bodyY + 24.0f, FONT_SUBTITLE, COLOR_TEXT_MUTED,
                         state.busy ? std::string("Loading playlists...")
                                    : std::string("Press ") + GLYPH_A + " to load your playlists");
            } else {
                for (int i = 0; i < VISIBLE_ROWS; ++i) {
                    int idx = safeScroll + i;
                    if (idx < 0 || idx >= static_cast<int>(playlists->size())) break;
                    const Playlist& pl = (*playlists)[idx];
                    float ry = bodyY + i * ROW_HEIGHT;
                    bool sel = (idx == state.selectedIndex);
                    drawRowBg(ry, sel, false);
                    drawText(14.0f, ry + 4.0f, FONT_ROW_TITLE, sel ? COLOR_TEXT_PRIMARY : COLOR_TEXT_SECOND, fitText(pl.title, FONT_ROW_TITLE, 220.0f));
                    drawText(14.0f, ry + 21.0f, FONT_CAPTION, COLOR_TEXT_MUTED,
                             fitText(pl.subtitle.empty() ? "Playlist" : pl.subtitle, FONT_CAPTION, 260.0f));
                    drawTextRight(BOT_WIDTH - 12.0f, ry + 13.0f, FONT_CAPTION, COLOR_TEXT_DIM,
                                  std::string(GLYPH_X) + " DL  >");
                }
                drawMetroScrollbar(bodyY, static_cast<int>(playlists->size()), VISIBLE_ROWS, safeScroll, accent);
            }
        }
    } else {
        float listStartY = bodyY;
        int maxRows = VISIBLE_ROWS;
        if (state.activeTab == PivotTab::Search) {
            C2D_DrawRectSolid(12.0f, bodyY + 2.0f, 0.3f, BOT_WIDTH - 24.0f, 28.0f, COLOR_SURFACE_HI);
            C2D_DrawRectSolid(12.0f, bodyY + 29.0f, 0.35f, BOT_WIDTH - 24.0f, 1.5f, accent);
            std::string boxText = state.searchQuery.empty()
                ? (std::string("Tap here or ") + GLYPH_X + " to search YouTube Music")
                : ("Search: " + fitText(state.searchQuery, FONT_SUBTITLE, 220.0f));
            drawText(18.0f, bodyY + 6.0f, FONT_SUBTITLE,
                     state.searchQuery.empty() ? COLOR_TEXT_MUTED : COLOR_TEXT_PRIMARY, boxText);
            listStartY = bodyY + 30.0f;
            maxRows = 3;
        } else if (state.activeTab == PivotTab::Library && state.inPlaylistDetail) {
            C2D_DrawRectSolid(8.0f, bodyY, 0.3f, BOT_WIDTH - 16.0f, 24.0f, COLOR_SURFACE_HI);
            C2D_DrawRectSolid(8.0f, bodyY, 0.35f, 3.0f, 24.0f, accent);
            drawText(16.0f, bodyY + 4.0f, FONT_SUBTITLE, COLOR_TEXT_PRIMARY,
                      "< " + fitText(state.openPlaylistTitle, FONT_SUBTITLE, 220.0f));
            drawTextRight(BOT_WIDTH - 14.0f, bodyY + 5.0f, FONT_CAPTION, COLOR_TEXT_MUTED,
                          std::string(GLYPH_B) + " back");
            listStartY = bodyY + 28.0f;
            maxRows = 3;
        }

        const auto* tracks = state.visibleTracks;
        if (state.busy && (!tracks || tracks->empty())) {
            drawText(14.0f, listStartY + 24.0f, FONT_SUBTITLE, COLOR_TEXT_MUTED, "Loading...");
        } else if (!tracks || tracks->empty()) {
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
                drawRowBg(ry, sel, isNow);

                drawText(14.0f, ry + 4.0f, FONT_ROW_TITLE,
                         isNow ? accentText : (sel ? COLOR_TEXT_PRIMARY : COLOR_TEXT_SECOND),
                          fitText(item.title, FONT_ROW_TITLE, 200.0f));
                drawText(14.0f, ry + 21.0f, FONT_CAPTION, COLOR_TEXT_MUTED,
                          fitText(item.artist, FONT_CAPTION, 200.0f));
                std::string rightMeta = std::string(item.cached ? "SD " : "NET ") +
                                        (item.durationSec > 0.0 ? formatTime(item.durationSec) : "");
                drawTextRight(BOT_WIDTH - 12.0f, ry + 13.0f, FONT_CAPTION, COLOR_TEXT_DIM, rightMeta);
            }
        }
    }

    if (state.activeTab != PivotTab::Settings && !(state.activeTab == PivotTab::Library && !state.inPlaylistDetail)) {
        const auto* tracks = state.visibleTracks;
        int tot = tracks ? static_cast<int>(tracks->size()) : 0;
        int rowsShown = (state.activeTab == PivotTab::Search ||
                         (state.activeTab == PivotTab::Library && state.inPlaylistDetail)) ? 3 : VISIBLE_ROWS;
        float trackTop = (state.activeTab == PivotTab::Search ||
                          (state.activeTab == PivotTab::Library && state.inPlaylistDetail))
            ? bodyY + 30.0f : bodyY;
        drawMetroScrollbar(trackTop, tot, rowsShown, safeScroll, accent);
    }

    float barTop = BOT_HEIGHT - BOT_APPBAR_H;
    float cy = barTop + BOT_APPBAR_H * 0.5f;
    C2D_DrawRectSolid(0.0f, barTop, 0.3f, BOT_WIDTH, 1.0f, COLOR_DIVIDER);
    C2D_DrawRectSolid(0.0f, barTop + 1.0f, 0.25f, BOT_WIDTH, BOT_APPBAR_H - 1.0f, COLOR_BG);

    drawCircleOutline(52.0f, cy, 19.0f, 1.6f, COLOR_TEXT_SECOND, COLOR_BG);
    drawIconCentered(icons_prev_idx, 52.0f, cy, 22.0f);
    C2D_DrawCircleSolid(128.0f, cy, 0.4f, 21.0f, accent);
    drawIconCentered((state.playing && !state.paused) ? icons_pause_idx : icons_play_idx, 128.0f, cy, 24.0f);
    {
        u32 glyphColor = readableTextOn(accent);
        if (state.playing && !state.paused) {
            C2D_DrawRectSolid(122.0f, cy - 8.0f, 0.5f, 4.5f, 16.0f, glyphColor);
            C2D_DrawRectSolid(129.5f, cy - 8.0f, 0.5f, 4.5f, 16.0f, glyphColor);
        } else {
            C2D_DrawTriangle(122.0f, cy - 9.0f, glyphColor, 122.0f, cy + 9.0f, glyphColor, 137.0f, cy, glyphColor, 0.5f);
        }
    }
    drawCircleOutline(204.0f, cy, 19.0f, 1.6f, COLOR_TEXT_SECOND, COLOR_BG);
    drawIconCentered(icons_next_idx, 204.0f, cy, 22.0f);
    drawCircleOutline(276.0f, cy, 19.0f, 1.6f, COLOR_TEXT_MUTED,
                      state.sleepTimerActive ? accent : COLOR_SURFACE);
    drawIconCentered(icons_sleep_idx, 276.0f, cy, 22.0f);
}

} // namespace ytm

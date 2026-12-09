#pragma once

#include "audio/player.hpp"
#include "models.hpp"
#include "ui/cover_art.hpp"
#include <array>
#include <citro2d.h>
#include <string>
#include <vector>

namespace ytm {

struct RenderState {
    PivotTab activeTab = PivotTab::SdCard;
    int selectedIndex = 0;
    int scrollOffset = 0;

    bool showLyrics = false;
    bool hasTrack = false;
    const Track* currentTrack = nullptr;
    const CoverArt* coverArt = nullptr;
    const std::vector<LyricLine>* currentLyrics = nullptr;

    bool playing = false;
    bool paused = false;
    double elapsedSec = 0.0;
    double durationSec = 0.0;
    std::array<float, AudioPlayer::kVisBands> visLevels{};

    const std::vector<Track>* visibleTracks = nullptr;
    const std::vector<Playlist>* visiblePlaylists = nullptr;
    bool inPlaylistDetail = false;
    std::string openPlaylistTitle;

    std::string searchQuery;
    std::string statusBanner;
    std::string cacheSizeLabel;
    bool busy = false;

    bool signedIn = false;
    bool wifiConnected = false;
    int batteryPercent = 100;
    bool charging = false;
    AppSettings settings;
};

class Renderer {
public:
    Renderer();
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    bool init();
    void shutdown();

    void render(const RenderState& state);

    static u32 accentColorForIndex(int idx);
    static const char* accentNameForIndex(int idx);

private:
    void renderTopScreen(const RenderState& state, u32 accent);
    void renderBottomScreen(const RenderState& state, u32 accent);

    void drawText(float x, float y, float scale, u32 color, const std::string& text);
    void drawTextRight(float rightX, float y, float scale, u32 color, const std::string& text);
    void drawTextCentered(float centerX, float y, float scale, u32 color, const std::string& text);
    void drawCircleOutline(float cx, float cy, float r, float thickness, u32 color, u32 fillColor);
    void drawIconCentered(size_t iconIdx, float cx, float cy, float size);
    void drawAeroSprite(size_t idx, float x, float y, float z, float w, float h);
    void drawAeroSpriteCentered(size_t idx, float cx, float cy, float z, float size);
    void drawAeroGlassPanel(float x, float y, float z, float w, float h);
    void drawAeroPane(float x, float y, float z, float w, float h);
    void drawAeroRowSelected(float x, float y, float z, float w, float h);

    static std::string truncate(const std::string& s, size_t maxChars);
    static std::string formatTime(double sec);

    C3D_RenderTarget* m_topTarget = nullptr;
    C3D_RenderTarget* m_botTarget = nullptr;
    C2D_Font m_systemFont = nullptr;
    C2D_TextBuf m_textBuf = nullptr;
    C2D_SpriteSheet m_iconSheet = nullptr;
    C2D_SpriteSheet m_aeroSheet = nullptr;
    bool m_initialized = false;
};

} // namespace ytm

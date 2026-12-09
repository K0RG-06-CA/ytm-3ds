#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ytm {

enum class TrackSource {
    LocalSD,
    YouTubeMusic
};

enum class AudioFormat {
    Unknown,
    Mp3,
    Opus,
    Wav
};

struct LyricLine {
    double timeSec = 0.0;
    std::string text;
};

struct Track {
    std::string id;          // YouTube videoId or local filename stem
    std::string title;
    std::string artist;
    std::string album;
    std::string localPath;   // Non-empty if on SD card or cached
    std::string streamUrl;   // Resolved HTTPS audio URL (if online)
    std::string thumbnailUrl; // Album art JPEG URL (YouTube Music)
    double durationSec = 0.0;
    TrackSource source = TrackSource::LocalSD;
    AudioFormat format = AudioFormat::Unknown;
    bool cached = false;
    uint32_t accentColor = 0; // Optional per-track accent override
};

struct Playlist {
    std::string browseId;   // e.g. "VLLM" for Liked Songs, "VLPL..." for user playlists
    std::string title;
    std::string subtitle;
};

enum class PivotTab : int {
    Queue = 0,
    Home,
    Library,
    SdCard,
    Search,
    Settings,
    Count
};

enum class RepeatMode : int {
    Off = 0,
    All,
    One
};

enum class UiTheme : int {
    WinVista = 0,
    Metro = 1
};

enum class AeroWallpaper : int {
    Aurora      = 0,
    AsadalWater = 1,
    AsadalEco   = 2,
    Count       = 3
};

struct AppSettings {
    bool pocketModeEnabled   = true;  // Keep playing + LCD off when lid closes
    bool pocketShoulderSkip  = true;  // Allow L/R track skip while lid is closed
    bool offlineOnly         = false; // Skip network calls to maximize battery
    bool shuffle             = false;
    RepeatMode repeat        = RepeatMode::All;
    UiTheme uiTheme          = UiTheme::WinVista;
    AeroWallpaper wallpaper  = AeroWallpaper::Aurora;
    int accentIndex          = 0;     // 0=YTM Red, 1=WP Cyan, 2=Lime, 3=Amber, 4=Magenta, 5=Violet
    int authUser             = 0;     // Google X-Goog-AuthUser index (0..3) for Brand/secondary accounts
    std::string proxyUrl;             // Optional self-hosted audio proxy (e.g. http://192.168.1.50:8787)
    std::string proxyToken;           // Shared secret sent as X-Proxy-Token header
};

} // namespace ytm

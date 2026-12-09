#pragma once

#include "models.hpp"
#include <atomic>
#include <string>
#include <vector>

namespace ytm {

class SdLibrary {
public:
    static constexpr const char* kBaseDir     = "sdmc:/3ds/ytm-3ds";
    static constexpr const char* kMusicDir    = "sdmc:/3ds/ytm-3ds/music";
    static constexpr const char* kAltMusicDir = "sdmc:/music";
    static constexpr const char* kCacheDir    = "sdmc:/3ds/ytm-3ds/cache";
    static constexpr const char* kSettingsPath = "sdmc:/3ds/ytm-3ds/settings.json";

    static void ensureDirectories();
    static std::vector<Track> scanLocalTracks(std::atomic<bool>* cancelFlag = nullptr);

    static std::vector<LyricLine> parseLrcText(const std::string& lrcText);
    static std::vector<LyricLine> loadLyricsForTrack(const Track& track);
    static bool saveLyricsForTrack(const Track& track, const std::string& lrcText);

    static AudioFormat detectFormat(const std::string& path);
    static std::string sanitizeFilename(const std::string& name);

    static void loadSettings(AppSettings& settings);
    static void saveSettings(const AppSettings& settings);

    static uint64_t getCacheSizeBytes(std::atomic<bool>* cancelFlag = nullptr);
    static int clearCache(std::atomic<bool>* cancelFlag = nullptr);
};

} // namespace ytm

#pragma once

#include "models.hpp"
#include <atomic>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace ytm {

class YtmApi {
public:
    static void setProxy(const std::string& url, const std::string& token);
    static bool hasProxy();

    static std::vector<Track> searchSongs(const std::string& query, std::string* outError = nullptr,
                                          std::atomic<bool>* cancelFlag = nullptr);
    static std::vector<Track> fetchHomeFeed(std::string* outError = nullptr,
                                            std::atomic<bool>* cancelFlag = nullptr);

    // Authenticated library endpoints (requires cookies.txt / SAPISIDHASH)
    static std::vector<Playlist> fetchLibraryPlaylists(std::string* outError = nullptr,
                                                      std::atomic<bool>* cancelFlag = nullptr);
    static std::vector<Track> fetchPlaylistTracks(const std::string& browseId, std::string* outError = nullptr,
                                                  std::atomic<bool>* cancelFlag = nullptr);

    // Resolves an audio stream URL for a YouTube videoId (prefers Opus/WebM or MP3/M4A audio-only)
    static bool resolveAudioStream(const std::string& videoId,
                                   std::string& outUrl,
                                   AudioFormat& outFormat,
                                   double& outDurationSec,
                                   std::string* outError = nullptr,
                                   std::atomic<bool>* cancelFlag = nullptr);

    // Downloads a YouTube Music track to SD cache (or permanent music folder if savePermanent=true)
    static bool downloadTrack(Track& track,
                              bool savePermanent,
                              std::atomic<bool>* cancelFlag = nullptr,
                              std::string* outError = nullptr,
                              std::function<void(size_t, size_t)> onProgress = nullptr);

    // Fetches synced lyrics from LRCLib (with local .lrc fallback/cache)
    static std::vector<LyricLine> fetchSyncedLyrics(const Track& track,
                                                    std::atomic<bool>* cancelFlag = nullptr);

    // Downloads/caches the JPEG album thumbnail for a track and returns local path (empty on failure)
    static std::string fetchThumbnailToCache(const Track& track,
                                             std::atomic<bool>* cancelFlag = nullptr);
};

} // namespace ytm

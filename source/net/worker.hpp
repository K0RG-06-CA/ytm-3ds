#pragma once

#include "models.hpp"
#include <3ds.h>
#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace ytm {

enum class NetJobType {
    None = 0,
    SearchSongs,
    FetchHomeFeed,
    FetchLibraryPlaylists,
    FetchPlaylistTracks,
    StreamTrack,       // Download to SD cache and play
    DownloadTrack,     // Permanent offline download to SD music folder
    DownloadPlaylist,  // Bulk permanent download of a playlist
    FetchCover,        // Background thumbnail download + decode
    DecodeCover,       // Local cover decode (MP3 APIC / cached JPEG)
    FetchLyrics,       // Background LRCLib synced lyrics fetch
    ScanSdLibrary,     // SD music scan + cache size (off main thread)
    FetchCacheSize,    // Cache directory size only (off main thread)
    ClearCache         // Delete cache files (off main thread)
};

struct NetJob {
    NetJobType type = NetJobType::None;
    uint32_t seq = 0;
    uint32_t generation = 0;
    std::shared_ptr<std::atomic<bool>> cancelFlag;
    std::string query;          // Search query or playlist browseId
    std::string title;          // Playlist title for UI status
    Track track;                // Target track for stream/download/cover/lyrics
};

struct NetResult {
    NetJobType type = NetJobType::None;
    uint32_t seq = 0;
    uint32_t generation = 0;
    bool ok = false;
    bool cancelled = false;
    std::string error;
    std::string query;
    std::string title;
    std::string coverPath;
    std::vector<uint8_t> imageRgb;
    int imageW = 0;
    int imageH = 0;
    int savedCount = 0;
    int totalCount = 0;
    uint64_t cacheBytes = 0;
    Track track;
    std::vector<Track> tracks;
    std::vector<Playlist> playlists;
    std::vector<LyricLine> lyrics;
};

// Dedicated background worker thread for all HTTPS / InnerTube / download operations.
// Keeps the 3DS UI and audio playback at a smooth 60 FPS with live progress and B-button cancel.
class NetWorker {
public:
    NetWorker();
    ~NetWorker();

    NetWorker(const NetWorker&) = delete;
    NetWorker& operator=(const NetWorker&) = delete;

    bool start();
    void stop();

    uint32_t enqueue(NetJob job);
    void cancelAll();
    void cancelStreamOnly();

    bool isBusy() const { return m_busy.load(); }
    bool isStarted() const { return m_started.load(); }
    std::string progressText() const;
    std::vector<NetResult> takeResults();

private:
    static void threadEntry(void* arg);
    void workerLoop();
    void setProgressText(const std::string& text);
    void executeJob(const NetJob& job);
    void cancelLocked(bool emitResults);

    Thread m_thread = nullptr;
    mutable LightLock m_lock{};
    LightEvent m_wakeEvent{};

    std::atomic<bool> m_started{false};
    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_busy{false};
    std::atomic<uint32_t> m_nextSeq{1};
    uint32_t m_generation = 0; // guarded by m_lock
    std::shared_ptr<std::atomic<bool>> m_runningCancel; // guarded by m_lock
    NetJobType m_runningType = NetJobType::None;        // guarded by m_lock
    NetJob m_runningJob;                                 // guarded by m_lock
    bool m_hasRunningJob = false;                        // guarded by m_lock

    std::deque<NetJob> m_jobs;
    std::vector<NetResult> m_results;
    std::string m_progressText;
};

} // namespace ytm

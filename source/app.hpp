#pragma once

#include "audio/player.hpp"
#include "models.hpp"
#include "net/login_portal.hpp"
#include "net/worker.hpp"
#include "ui/renderer.hpp"
#include <3ds.h>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace ytm {

class App {
public:
    App();
    ~App();

    bool init();
    void run();
    void shutdown();

private:
    void handleInput(u32 kDown, u32 kHeld, const touchPosition& touch, bool lidClosed);
    void handleTouch(const touchPosition& touch);
    void updatePocketMode(bool lidClosed);
    void updateSystemStatus();
    void setBacklightsOff(bool off);
    static void aptHookCallback(APT_HookType hook, void* param);

    void pollLoginPortal();
    void pollWorkerResults();
    void startLoginPortal();
    void signOutAccount();

    void switchTab(PivotTab tab);
    void activateSelectedItem();
    void playTrackFromList(const std::vector<Track>& list, int index);
    void playTrack(Track track);
    void startPlaybackLocal(const Track& track);
    void nextTrack();
    void prevTrack();
    void triggerSearchKeyboard();
    void loadHomeFeed();
    void loadLibraryPlaylists();
    void openPlaylist(int index);
    void downloadSelectedTrack();
    void downloadSelectedPlaylist();
    void reloadAccount();
    void loadCoverArtLocal(const Track& track);
    void enqueueLyricsIfNeeded();
    void refreshCacheSizeLabel();
    uint32_t enqueueJob(NetJob job);
    uint32_t enqueueSdScan();
    void setCacheSizeLabel(uint64_t bytes);
    void processAptSuspend();

    const std::vector<Track>* currentList() const;
    int currentListCount() const;
    void clampSelection();

    Renderer m_renderer;
    AudioPlayer m_player;
    CoverArt m_coverArt;
    NetWorker m_netWorker;
    LoginPortal m_loginPortal;

    aptHookCookie m_aptHookCookie{};
    bool m_initialized = false;
    bool m_gfxReady = false;
    bool m_romfsReady = false;
    bool m_aptHookRegistered = false;
    bool m_rendererReady = false;

    u32* m_socBuffer = nullptr;
    bool m_socReady = false;
    bool m_ptmuReady = false;
    bool m_acReady = false;

    AppSettings m_settings;
    PivotTab m_activeTab = PivotTab::SdCard;
    int m_selectedIndex = 0;
    int m_scrollOffset = 0;
    bool m_showLyrics = false;

    std::vector<Track> m_sdTracks;
    std::vector<Track> m_homeTracks;
    std::vector<Track> m_searchTracks;
    std::vector<Playlist> m_playlists;
    std::vector<Track> m_playlistTracks;
    bool m_inPlaylistDetail = false;
    std::string m_openPlaylistTitle;
    std::vector<Track> m_queue;
    int m_queueIndex = -1;

    bool m_hasTrack = false;
    Track m_currentTrack;
    std::vector<LyricLine> m_currentLyrics;
    bool m_lyricsFetchedOnline = false;
    uint32_t m_activeStreamSeq = 0;

    std::string m_searchQuery;
    std::string m_statusBanner;
    std::string m_cacheSizeLabel;
    int m_statusTimerFrames = 0;
    bool m_cacheDirty = true;

    bool m_wifiConnected = false;
    int m_batteryPercent = 100;
    bool m_charging = false;
    int m_statusPollCounter = 0;
    int m_shellPollCounter = 0;
    bool m_lidClosed = false;

    int m_navRepeatDir = 0;
    int m_navRepeatTimer = 0;

    bool m_manualScreenOff = false;
    bool m_backlightsOff = false;
    bool m_sleepDisabled = false;
    bool m_prevTouchDown = false;
    bool m_sdScanInitialPending = false;
    std::atomic<bool> m_aptSuspendPending{false};
    std::atomic<bool> m_aptRestorePending{false};
};

} // namespace ytm

#include "app.hpp"
#include "net/auth.hpp"
#include "net/http.hpp"
#include "net/ytm_api.hpp"
#include "storage/sd_library.hpp"
#include "ui/theme.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <malloc.h>

namespace ytm {

namespace {
constexpr size_t kSocBufSize = 0x100000; // 1 MB aligned socket buffer
} // namespace

App::App() = default;

App::~App() {
    shutdown();
}

bool App::init() {
    if (m_initialized) return true;

    // Enable New 3DS / New 2DS XL 804 MHz CPU + L2 cache speedup
    osSetSpeedupEnable(true);
    srand(static_cast<unsigned>(osGetTime()));

    gfxInitDefault();
    m_gfxReady = true;

    m_romfsReady  = R_SUCCEEDED(romfsInit());
    m_ptmuReady   = R_SUCCEEDED(ptmuInit());
    m_acReady     = R_SUCCEEDED(acInit());

    aptHook(&m_aptHookCookie, App::aptHookCallback, this);
    m_aptHookRegistered = true;

    m_socBuffer = static_cast<u32*>(memalign(0x1000, kSocBufSize));
    if (m_socBuffer && R_SUCCEEDED(socInit(m_socBuffer, kSocBufSize))) {
        m_socReady = true;
    }

    HttpClient::init();
    SdLibrary::ensureDirectories();
    SdLibrary::loadSettings(m_settings);
    YtmAuth::setAuthUser(m_settings.authUser);
    YtmApi::setProxy(m_settings.proxyUrl, m_settings.proxyToken);
    bool signedIn = YtmAuth::loadFromSd();

    m_rendererReady = m_renderer.init();
    if (!m_rendererReady) {
        m_initialized = true;
        shutdown();
        return false;
    }
    if (!m_player.init()) {
        m_statusBanner = "Audio player failed to start";
        m_statusTimerFrames = 180;
    }
    if (!m_netWorker.start()) {
        m_statusBanner = "Network worker failed to start";
        m_statusTimerFrames = 180;
    }

    // SD scan runs on the worker thread (R4): run() must reach aptMainLoop()
    // fast so the HOME button stays responsive. Result switches to the SD
    // tab when the scan lands, unless the user navigates first.
    if (signedIn) {
        m_activeTab = PivotTab::Library;
        m_statusBanner = "Google account loaded";
        m_statusTimerFrames = 180;
    } else {
        m_activeTab = PivotTab::Search;
    }
    m_sdScanInitialPending = (enqueueSdScan() != 0);

    updateSystemStatus();
    if (m_activeTab == PivotTab::Library && signedIn && !m_settings.offlineOnly && m_wifiConnected) {
        loadLibraryPlaylists();
    }
    m_initialized = true;
    return true;
}

void App::shutdown() {
    if (!m_initialized && !m_gfxReady) return;
    m_initialized = false;

    // Unhook first so no APT callback can fire into half-stopped subsystems.
    if (m_aptHookRegistered) {
        aptUnhook(&m_aptHookCookie);
        m_aptHookRegistered = false;
    }

    m_loginPortal.stop();
    m_netWorker.stop();

    setBacklightsOff(false);

    m_player.shutdown();
    if (m_sleepDisabled) {
        aptSetSleepAllowed(true);
        m_sleepDisabled = false;
    }
    SdLibrary::saveSettings(m_settings);
    m_coverArt.clear();
    if (m_rendererReady) {
        m_renderer.shutdown();
        m_rendererReady = false;
    }
    if (m_netWorker.isStarted()) {
        m_netWorker.stop(); // retry join before HTTP/socket teardown
    }
    HttpClient::shutdown();
    YtmAuth::clear();

    if (m_socReady) {
        socExit();
        m_socReady = false;
    }
    if (m_socBuffer) {
        free(m_socBuffer);
        m_socBuffer = nullptr;
    }
    if (m_acReady)     { acExit();     m_acReady = false; }
    if (m_ptmuReady)   { ptmuExit();   m_ptmuReady = false; }
    if (m_romfsReady)  { romfsExit();  m_romfsReady = false; }
    if (m_gfxReady)    { gfxExit();    m_gfxReady = false; }
}

void App::aptHookCallback(APT_HookType hook, void* param) {
    auto* self = static_cast<App*>(param);
    if (!self) return;
    // Hook thread only records intent. All IPC and stops run on the main
    // loop in processAptSuspend(), never from this callback context.
    if (hook == APTHOOK_ONSUSPEND || hook == APTHOOK_ONEXIT) {
        self->m_aptSuspendPending.store(true);
    } else if (hook == APTHOOK_ONRESTORE) {
        self->m_aptRestorePending.store(true);
    }
}

void App::processAptSuspend() {
    if (m_aptSuspendPending.exchange(false)) {
        // Silence audio first; network/portal stops may take longer.
        if (m_player.isPlaying() && !m_player.isPaused()) {
            m_player.setPaused(true);
        }
        m_netWorker.cancelAll();
        m_lyricsFetchedOnline = false;
        m_loginPortal.stop();
        // Backlights stay as-is during suspend; ONRESTORE powers them on.
        m_manualScreenOff = false;
        if (m_sleepDisabled) {
            aptSetSleepAllowed(true);
            m_sleepDisabled = false;
        }
    }
    if (m_aptRestorePending.exchange(false) && m_backlightsOff) {
        setBacklightsOff(false);
    }
}

void App::setBacklightsOff(bool off) {
    if (m_backlightsOff == off) return;
    // Open gsp::Lcd only for the duration of the backlight toggle; holding it open blocks HOME Menu.
    if (R_SUCCEEDED(gspLcdInit())) {
        Result res = off ? GSPLCD_PowerOffBacklight(GSPLCD_SCREEN_BOTH)
                         : GSPLCD_PowerOnBacklight(GSPLCD_SCREEN_BOTH);
        gspLcdExit();
        if (R_SUCCEEDED(res)) {
            m_backlightsOff = off;
        }
    }
}

void App::updatePocketMode(bool lidClosed) {
    bool audioActive = m_player.isPlaying();
    if (!audioActive && m_manualScreenOff) {
        m_manualScreenOff = false;
    }

    bool keepAwake = m_settings.pocketModeEnabled && audioActive;
    if (keepAwake != m_sleepDisabled) {
        aptSetSleepAllowed(!keepAwake);
        m_sleepDisabled = keepAwake;
    }

    bool shouldCutLcd = (lidClosed && keepAwake) || (m_manualScreenOff && audioActive);
    setBacklightsOff(shouldCutLcd);
}

void App::updateSystemStatus() {
    if (m_acReady) {
        u32 wifi = 0;
        if (R_SUCCEEDED(ACU_GetWifiStatus(&wifi))) {
            m_wifiConnected = (wifi != 0);
        }
    }
    if (m_ptmuReady) {
        u8 batLevel = 5;
        u8 chg = 0;
        if (R_SUCCEEDED(PTMU_GetBatteryLevel(&batLevel))) {
            static constexpr int kPct[6] = {0, 10, 25, 50, 75, 100};
            m_batteryPercent = kPct[std::min<u8>(batLevel, 5)];
        }
        if (R_SUCCEEDED(PTMU_GetBatteryChargeState(&chg))) {
            m_charging = (chg != 0);
        }
    }
}

void App::pollLoginPortal() {
    if (!m_loginPortal.isRunning()) return;
    std::string msg;
    LoginPortalEvent ev = m_loginPortal.poll(&msg);
    if (ev == LoginPortalEvent::SignedIn || ev == LoginPortalEvent::ProxySaved) {
        if (m_loginPortal.hasSubmittedProxy()) {
            m_settings.proxyUrl = m_loginPortal.submittedProxyUrl();
            m_settings.proxyToken = m_loginPortal.submittedProxyToken();
            YtmApi::setProxy(m_settings.proxyUrl, m_settings.proxyToken);
            SdLibrary::saveSettings(m_settings);
        }
        if (ev == LoginPortalEvent::SignedIn) {
            m_playlists.clear();
            m_homeTracks.clear();
            m_inPlaylistDetail = false;
            m_statusBanner = !msg.empty() ? msg : "Signed in! Loading playlists...";
            m_statusTimerFrames = 180;
            if (!m_settings.offlineOnly && m_wifiConnected) {
                loadLibraryPlaylists();
            }
        } else {
            m_statusBanner = !msg.empty() ? msg : "Stream Proxy saved!";
            m_statusTimerFrames = 180;
        }
    } else if (ev == LoginPortalEvent::Error && !msg.empty()) {
        m_statusBanner = msg;
        m_statusTimerFrames = 180;
    }
}

void App::pollWorkerResults() {
    auto results = m_netWorker.takeResults();
    for (auto& res : results) {
        switch (res.type) {
            case NetJobType::SearchSongs:
                m_searchTracks = std::move(res.tracks);
                if (m_activeTab == PivotTab::Search) {
                    m_selectedIndex = 0;
                    m_scrollOffset = 0;
                }
                if (!res.error.empty()) {
                    m_statusBanner = "Search failed: " + res.error;
                } else if (m_searchTracks.empty()) {
                    m_statusBanner = "No songs found";
                } else {
                    m_statusBanner = "Found " + std::to_string(m_searchTracks.size()) + " songs";
                }
                m_statusTimerFrames = 180;
                break;

            case NetJobType::FetchHomeFeed:
                m_homeTracks = std::move(res.tracks);
                if (m_activeTab == PivotTab::Home) {
                    m_selectedIndex = 0;
                    m_scrollOffset = 0;
                }
                if (!res.error.empty()) {
                    m_statusBanner = "Home feed error: " + res.error;
                } else {
                    m_statusBanner = "Loaded " + std::to_string(m_homeTracks.size()) +
                                     (YtmAuth::isSignedIn() ? " personalized tracks" : " chart tracks");
                }
                m_statusTimerFrames = 180;
                break;

            case NetJobType::FetchLibraryPlaylists:
                m_playlists = std::move(res.playlists);
                if (m_activeTab == PivotTab::Library && !m_inPlaylistDetail) {
                    m_selectedIndex = 0;
                    m_scrollOffset = 0;
                }
                if (!res.error.empty()) {
                    m_statusBanner = "Library error: " + res.error;
                } else {
                    m_statusBanner = "Synced " + std::to_string(m_playlists.size()) + " playlists";
                }
                m_statusTimerFrames = 180;
                break;

            case NetJobType::FetchPlaylistTracks:
                if (!res.error.empty()) {
                    m_statusBanner = "Playlist error: " + res.error;
                    m_statusTimerFrames = 180;
                } else {
                    m_playlistTracks = std::move(res.tracks);
                    m_openPlaylistTitle = res.title;
                    m_inPlaylistDetail = true;
                    m_activeTab = PivotTab::Library;
                    m_selectedIndex = 0;
                    m_scrollOffset = 0;
                    m_statusBanner = "Loaded " + std::to_string(m_playlistTracks.size()) + " tracks";
                    m_statusTimerFrames = 150;
                }
                break;

            case NetJobType::StreamTrack:
                if (res.seq != m_activeStreamSeq) break; // User already picked another track
                if (res.cancelled) {
                    m_activeStreamSeq = 0;
                    m_statusBanner = "Buffering cancelled";
                    m_statusTimerFrames = 120;
                    break;
                }
                if (!res.ok) {
                    m_statusBanner = "Stream error: " + res.error;
                    m_statusTimerFrames = 240;
                    break;
                }
                m_cacheDirty = true;
                m_currentTrack = res.track;
                if (m_queueIndex >= 0 && m_queueIndex < static_cast<int>(m_queue.size()) &&
                    m_queue[m_queueIndex].id == res.track.id) {
                    m_queue[m_queueIndex] = res.track;
                }
                startPlaybackLocal(res.track);
                break;

            case NetJobType::DownloadTrack:
                if (res.cancelled) {
                    m_statusBanner = "Download cancelled";
                } else if (res.ok) {
                    enqueueSdScan();
                    m_statusBanner = "Saved to SD card for offline play!";
                } else {
                    m_statusBanner = "Download failed: " + res.error;
                }
                m_statusTimerFrames = 200;
                break;

            case NetJobType::DownloadPlaylist:
                enqueueSdScan();
                if (res.cancelled) {
                    m_statusBanner = "Cancelled after " + std::to_string(res.savedCount) + " tracks";
                } else if (!res.error.empty()) {
                    m_statusBanner = "Playlist error: " + res.error;
                } else {
                    m_statusBanner = "Saved " + std::to_string(res.savedCount) + "/" +
                                     std::to_string(res.totalCount) + " tracks from " + res.title;
                }
                m_statusTimerFrames = 240;
                break;

            case NetJobType::FetchCover:
                if (res.ok && m_hasTrack && res.track.id == m_currentTrack.id) {
                    m_cacheDirty = true;
                    m_coverArt.loadFromJpegFile(res.coverPath);
                }
                break;

            case NetJobType::FetchLyrics:
                if (res.cancelled) {
                    m_lyricsFetchedOnline = false; // allow retry on next toggle/play
                } else if (res.ok && m_hasTrack && res.track.id == m_currentTrack.id) {
                    m_currentLyrics = std::move(res.lyrics);
                }
                break;

            case NetJobType::ScanSdLibrary:
                if (res.cancelled) {
                    m_sdScanInitialPending = false;
                    break;
                }
                m_sdTracks = std::move(res.tracks);
                setCacheSizeLabel(res.cacheBytes);
                if (m_sdScanInitialPending) {
                    m_sdScanInitialPending = false;
                    if (!m_sdTracks.empty()) {
                        m_queue = m_sdTracks;
                        m_activeTab = PivotTab::SdCard;
                        m_selectedIndex = 0;
                        m_scrollOffset = 0;
                        m_statusBanner = "Loaded " + std::to_string(m_sdTracks.size()) + " SD tracks";
                        m_statusTimerFrames = 180;
                    }
                }
                clampSelection();
                break;

            case NetJobType::FetchCacheSize:
                if (res.cancelled) break;
                setCacheSizeLabel(res.cacheBytes);
                break;

            case NetJobType::ClearCache:
                m_cacheDirty = true;
                if (res.cancelled) {
                    m_statusBanner = "Cache clear stopped after " + std::to_string(res.savedCount) + " files";
                } else {
                    m_statusBanner = "Cleared " + std::to_string(res.savedCount) + " cached files from SD";
                }
                m_statusTimerFrames = 180;
                refreshCacheSizeLabel();
                break;

            default:
                break;
        }
    }
}

void App::startLoginPortal() {
    if (m_settings.offlineOnly) {
        m_statusBanner = "Disable Offline Only in Config first";
        m_statusTimerFrames = 180;
        return;
    }
    if (!m_wifiConnected || !m_socReady) {
        m_statusBanner = "Connect to Wi-Fi to use Wi-Fi Sign-In";
        m_statusTimerFrames = 180;
        return;
    }
    if (m_loginPortal.start(8080, m_settings.proxyUrl, m_settings.proxyToken)) {
        m_activeTab = PivotTab::Library;
        m_inPlaylistDetail = false;
        m_statusBanner = "Open " + m_loginPortal.url() + " on phone/PC";
        m_statusTimerFrames = 240;
    } else {
        m_statusBanner = "Could not start Wi-Fi portal (check Wi-Fi)";
        m_statusTimerFrames = 180;
    }
}

void App::signOutAccount() {
    m_netWorker.cancelAll();
    m_loginPortal.stop();
    YtmAuth::signOut();
    m_playlists.clear();
    m_playlistTracks.clear();
    m_homeTracks.clear();
    m_inPlaylistDetail = false;
    m_statusBanner = "Signed out of Google account";
    m_statusTimerFrames = 180;
}

void App::run() {
    while (aptMainLoop()) {
        hidScanInput();
        u32 kDown = hidKeysDown();
        u32 kHeld = hidKeysHeld();
        touchPosition touch{};
        hidTouchRead(&touch);

        // Detect 3DS / 2DS lid state every 10 frames (~6 Hz) to avoid per-frame IPC overhead
        if (m_ptmuReady && (++m_shellPollCounter >= 10 || m_backlightsOff)) {
            m_shellPollCounter = 0;
            u8 shellOpen = 1;
            if (R_SUCCEEDED(PTMU_GetShellState(&shellOpen))) {
                m_lidClosed = (shellOpen == 0);
            }
        }
        bool lidClosed = m_lidClosed;

        // Poll non-blocking Wi-Fi login portal and background network worker results
        processAptSuspend();
        pollLoginPortal();
        pollWorkerResults();

        // Auto-advance when track finishes naturally
        if (m_player.hasFinished()) {
            m_player.clearFinished();
            if (m_settings.repeat == RepeatMode::One && m_hasTrack) {
                playTrack(m_currentTrack);
            } else {
                nextTrack();
            }
        }

        // Update sleep-prevention & LCD backlights for Pocket Mode
        updatePocketMode(lidClosed);

        // Exit combo: START + SELECT (only when lid is open)
        if (!lidClosed && (kHeld & KEY_START) && (kDown & KEY_SELECT)) {
            break;
        }

        handleInput(kDown, kHeld, touch, lidClosed);

        if (++m_statusPollCounter >= 120) {
            m_statusPollCounter = 0;
            updateSystemStatus();
        }
        if (m_statusTimerFrames > 0) {
            if (--m_statusTimerFrames == 0) {
                m_statusBanner.clear();
            }
        }

        // When screens are off (lid closed or manual pocket screen-off), sleep 32ms (~30Hz polling) to maximize battery
        if (m_backlightsOff) {
            svcSleepThread(32 * 1000 * 1000);
            continue;
        }

        std::string workerStatus = m_netWorker.progressText();

        RenderState rs;
        rs.activeTab = m_activeTab;
        rs.selectedIndex = m_selectedIndex;
        rs.scrollOffset = m_scrollOffset;
        rs.showLyrics = m_showLyrics;
        rs.hasTrack = m_hasTrack;
        rs.currentTrack = m_hasTrack ? &m_currentTrack : nullptr;
        rs.coverArt = &m_coverArt;
        rs.currentLyrics = &m_currentLyrics;
        rs.playing = m_player.isPlaying();
        rs.paused = m_player.isPaused();
        rs.elapsedSec = m_player.getPositionSec();
        rs.durationSec = m_player.getDurationSec();
        rs.visLevels = m_player.getVisualizerLevels();
        rs.visibleTracks = currentList();
        rs.visiblePlaylists = &m_playlists;
        rs.inPlaylistDetail = m_inPlaylistDetail;
        rs.openPlaylistTitle = m_openPlaylistTitle;
        rs.queueIndex = m_queueIndex;
        rs.queueCount = static_cast<int>(m_queue.size());
        rs.searchQuery = m_searchQuery;
        rs.statusBanner = !workerStatus.empty() ? workerStatus : m_statusBanner;
        {
            std::string lower = rs.statusBanner;
            for (char& c : lower) {
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
            }
            rs.bannerIsError = lower.find("error") != std::string::npos ||
                               lower.find("failed") != std::string::npos ||
                               lower.find("invalid") != std::string::npos ||
                               lower.find("expired") != std::string::npos ||
                               lower.find("locked") != std::string::npos ||
                               lower.find("could not") != std::string::npos ||
                               lower.find("no wi-fi") != std::string::npos;
        }
        rs.sleepTimerActive = m_manualScreenOff;
        rs.cacheSizeLabel = m_cacheSizeLabel;
        rs.busy = m_netWorker.isBusy();
        rs.signedIn = YtmAuth::isSignedIn();
        rs.loginPortalActive = m_loginPortal.isRunning();
        rs.loginPortalUrl = m_loginPortal.url();
        rs.loginPortalPin = m_loginPortal.pin();
        rs.loginPortalRemainingSec = m_loginPortal.secondsRemaining();
        rs.wifiConnected = m_wifiConnected;
        rs.batteryPercent = m_batteryPercent;
        rs.charging = m_charging;
        rs.settings = m_settings;

        m_renderer.render(rs);
    }
}

void App::handleInput(u32 kDown, u32 kHeld, const touchPosition& touch, bool lidClosed) {
    // Pocket-locked input handling when lid is closed or screens are manually off
    if (lidClosed || m_manualScreenOff) {
        if (!lidClosed && (kDown & KEY_SELECT)) {
            m_manualScreenOff = false;
            return;
        }
        if (m_settings.pocketShoulderSkip) {
            if (kDown & KEY_L) prevTrack();
            if (kDown & KEY_R) nextTrack();
        }
        if (kDown & KEY_START) {
            m_player.togglePause();
        }
        return;
    }

    // Manual screen-off toggle (SELECT)
    if (kDown & KEY_SELECT) {
        m_manualScreenOff = true;
        return;
    }

    // Toggle Top Screen Lyrics / Now Playing (Y)
    if (kDown & KEY_Y) {
        m_showLyrics = !m_showLyrics;
        if (m_showLyrics) {
            enqueueLyricsIfNeeded();
        }
    }

    // B: cancel Wi-Fi login portal, cancel active download, or back out of playlist
    if (kDown & KEY_B) {
        if (m_loginPortal.isRunning()) {
            m_loginPortal.stop();
            m_statusBanner = "Wi-Fi Sign-In cancelled";
            m_statusTimerFrames = 120;
            return;
        }
        if (m_netWorker.isBusy()) {
            m_netWorker.cancelAll();
            m_lyricsFetchedOnline = false;
            m_statusBanner = "Cancelling...";
            m_statusTimerFrames = 120;
            return;
        }
        if (m_activeTab == PivotTab::Library && m_inPlaylistDetail) {
            m_inPlaylistDetail = false;
            m_selectedIndex = 0;
            m_scrollOffset = 0;
            return;
        }
    }

    // Play / Pause (START)
    if (kDown & KEY_START) {
        if (m_player.isPlaying()) {
            m_player.togglePause();
        } else if (m_hasTrack) {
            playTrack(m_currentTrack);
        }
    }

    // Track Skip (L / R)
    if (kDown & KEY_L) prevTrack();
    if (kDown & KEY_R) nextTrack();

    // Pivot Tab Switch (ZL / ZR on New 3DS / New 2DS XL, or D-Pad Left/Right)
    if (kDown & (KEY_ZL | KEY_DLEFT)) {
        int next = (static_cast<int>(m_activeTab) + static_cast<int>(PivotTab::Count) - 1) %
                   static_cast<int>(PivotTab::Count);
        switchTab(static_cast<PivotTab>(next));
    }
    if (kDown & (KEY_ZR | KEY_DRIGHT)) {
        int next = (static_cast<int>(m_activeTab) + 1) % static_cast<int>(PivotTab::Count);
        switchTab(static_cast<PivotTab>(next));
    }

    // Seek with C-Stick Left & Right
    if (kDown & KEY_CSTICK_LEFT)  m_player.seekRelative(-10.0);
    if (kDown & KEY_CSTICK_RIGHT) m_player.seekRelative(10.0);

    // List Navigation (D-Pad / Circle Pad Up & Down with smooth key repeat)
    int count = currentListCount();
    bool hasSubHeader = (m_activeTab == PivotTab::Search) ||
                        (m_activeTab == PivotTab::Library && m_inPlaylistDetail);
    int maxVisible = hasSubHeader ? 3 : theme::VISIBLE_ROWS;

    int navStep = 0;
    bool holdUp   = (kHeld & (KEY_DUP | KEY_CPAD_UP)) != 0;
    bool holdDown = (kHeld & (KEY_DDOWN | KEY_CPAD_DOWN)) != 0;
    if (kDown & (KEY_DUP | KEY_CPAD_UP)) {
        navStep = -1;
        m_navRepeatDir = -1;
        m_navRepeatTimer = 14;
    } else if (kDown & (KEY_DDOWN | KEY_CPAD_DOWN)) {
        navStep = 1;
        m_navRepeatDir = 1;
        m_navRepeatTimer = 14;
    } else if (holdUp && m_navRepeatDir == -1) {
        if (--m_navRepeatTimer <= 0) {
            navStep = -1;
            m_navRepeatTimer = 4;
        }
    } else if (holdDown && m_navRepeatDir == 1) {
        if (--m_navRepeatTimer <= 0) {
            navStep = 1;
            m_navRepeatTimer = 4;
        }
    } else {
        m_navRepeatDir = 0;
        m_navRepeatTimer = 0;
    }

    if (navStep != 0 && count > 0) {
        m_selectedIndex = (m_selectedIndex + count + navStep) % count;
        clampSelection();
    }
    if (m_selectedIndex < m_scrollOffset) m_scrollOffset = m_selectedIndex;
    if (m_selectedIndex >= m_scrollOffset + maxVisible) {
        m_scrollOffset = m_selectedIndex - maxVisible + 1;
    }

    // Activate selected item (A)
    if (kDown & KEY_A) {
        activateSelectedItem();
    }

    // X: Search keyboard / Rescan SD / Reload SD cookies / Download Playlist / Download Track
    if (kDown & KEY_X) {
        if (m_activeTab == PivotTab::Search) {
            triggerSearchKeyboard();
        } else if (m_activeTab == PivotTab::SdCard) {
            enqueueSdScan();
            m_statusBanner = "Rescanning SD card...";
            m_statusTimerFrames = 150;
        } else if (m_activeTab == PivotTab::Library && !m_inPlaylistDetail) {
            if (!YtmAuth::isSignedIn()) {
                reloadAccount();
            } else {
                downloadSelectedPlaylist();
            }
        } else {
            downloadSelectedTrack();
        }
    }

    // Touch screen handling (edge-triggered tap + continuous scrollbar drag)
    bool touchDown = (kHeld & KEY_TOUCH) != 0;
    if (touchDown && !m_prevTouchDown) {
        handleTouch(touch);
    } else if (touchDown && m_prevTouchDown && touch.px >= 292 &&
               touch.py >= static_cast<u16>(theme::AERO_LIST_TOP) &&
               touch.py < static_cast<u16>(theme::BOT_HEIGHT - theme::BOT_APPBAR_H)) {
        handleTouch(touch);
    }
    m_prevTouchDown = touchDown;
}

void App::handleTouch(const touchPosition& touch) {
    float tx = static_cast<float>(touch.px);
    float ty = static_cast<float>(touch.py);
    bool aero = (m_settings.uiTheme == UiTheme::WinVista);

    // 1. Top Tab Bar
    float tabBarH = aero ? theme::AERO_TAB_H : theme::BOT_PIVOT_H;
    if (ty <= tabBarH) {
        int tabCount = static_cast<int>(PivotTab::Count);
        if (aero) {
            int tapped = static_cast<int>(tx / (theme::BOT_WIDTH / static_cast<float>(tabCount)));
            tapped = std::max(0, std::min(tabCount - 1, tapped));
            switchTab(static_cast<PivotTab>(tapped));
        } else {
            // Metro pivot draws all 6 tabs in fixed order, 52px slots from x=8.
            int activeIdx = static_cast<int>(m_activeTab);
            int slot = static_cast<int>((tx - 8.0f) / 52.0f);
            if (slot < 0) slot = 0;
            if (slot > tabCount - 1) slot = tabCount - 1;
            if (slot != activeIdx) {
                switchTab(static_cast<PivotTab>(slot));
            }
        }
        return;
    }

    // 2. Bottom Transport Bar (y: 196 .. 240)
    float barTop = theme::BOT_HEIGHT - theme::BOT_APPBAR_H;
    if (ty >= barTop) {
        if (tx < 90.0f) {
            prevTrack();
        } else if (tx < 166.0f) {
            if (m_player.isPlaying()) m_player.togglePause();
            else if (m_hasTrack) playTrack(m_currentTrack);
        } else if (tx < 240.0f) {
            nextTrack();
        } else {
            m_manualScreenOff = true;
        }
        return;
    }

    // 3. Sub-header taps (Search box, Playlist back bar, or Library Sign-In)
    float bodyY = aero ? theme::AERO_LIST_TOP : (theme::BOT_PIVOT_H + 4.0f);
    float rowH  = aero ? theme::AERO_ROW_H : theme::ROW_HEIGHT;
    float listStartY = bodyY;
    int maxRows = aero ? theme::AERO_VIS_ROWS : theme::VISIBLE_ROWS;
    if (m_activeTab == PivotTab::Search) {
        if (ty >= bodyY && ty <= bodyY + 30.0f) {
            triggerSearchKeyboard();
            return;
        }
        listStartY = aero ? theme::AERO_LIST_SUB_Y : (bodyY + 30.0f);
        maxRows = aero ? theme::AERO_SUB_ROWS : 3;
    } else if (m_activeTab == PivotTab::Library && m_inPlaylistDetail) {
        if (ty >= bodyY && ty <= bodyY + 28.0f) {
            m_inPlaylistDetail = false;
            m_selectedIndex = 0;
            m_scrollOffset = 0;
            return;
        }
        listStartY = aero ? theme::AERO_LIST_SUB_Y : (bodyY + 28.0f);
        maxRows = aero ? theme::AERO_SUB_ROWS : 3;
    } else if (m_activeTab == PivotTab::Library && !YtmAuth::isSignedIn()) {
        if (!m_loginPortal.isRunning()) {
            startLoginPortal();
        }
        return;
    } else if (m_activeTab == PivotTab::Library && !m_inPlaylistDetail && m_playlists.empty()) {
        loadLibraryPlaylists();
        return;
    }

    // 4. Right-edge Scrollbar tap/drag (Win Vista)
    int count = currentListCount();
    if (aero && tx >= 292.0f && ty >= listStartY && ty < barTop && count > maxRows) {
        float ratio = (ty - listStartY) / std::max(1.0f, (barTop - 8.0f) - listStartY);
        ratio = std::max(0.0f, std::min(1.0f, ratio));
        int maxOff = count - maxRows;
        m_scrollOffset = static_cast<int>(ratio * static_cast<float>(maxOff) + 0.5f);
        m_selectedIndex = std::min(count - 1, std::max(m_scrollOffset, m_selectedIndex));
        if (m_selectedIndex >= m_scrollOffset + maxRows) {
            m_selectedIndex = m_scrollOffset + maxRows - 1;
        }
        return;
    }

    // 5. List row tap
    if (ty >= listStartY) {
        int row = static_cast<int>((ty - listStartY) / rowH);
        if (row >= 0 && row < maxRows) {
            int idx = m_scrollOffset + row;
            if (idx >= 0 && idx < count) {
                m_selectedIndex = idx;
                activateSelectedItem();
            }
        }
    }
}

void App::switchTab(PivotTab tab) {
    m_sdScanInitialPending = false;
    m_activeTab = tab;
    m_selectedIndex = 0;
    m_scrollOffset = 0;
    if (tab == PivotTab::Home && m_homeTracks.empty() && !m_settings.offlineOnly && m_wifiConnected) {
        loadHomeFeed();
    } else if (tab == PivotTab::Library && YtmAuth::isSignedIn() && m_playlists.empty() &&
               !m_settings.offlineOnly && m_wifiConnected) {
        loadLibraryPlaylists();
    } else if (tab == PivotTab::Settings && m_cacheDirty) {
        refreshCacheSizeLabel();
    }
}

void App::activateSelectedItem() {
    if (m_activeTab == PivotTab::Settings) {
        switch (m_selectedIndex) {
            case 0:
                m_settings.uiTheme = (m_settings.uiTheme == UiTheme::WinVista)
                    ? UiTheme::Metro : UiTheme::WinVista;
                break;
            case 1: {
                int cnt = static_cast<int>(AeroWallpaper::Count);
                int next = (static_cast<int>(m_settings.wallpaper) + 1) % cnt;
                m_settings.wallpaper = static_cast<AeroWallpaper>(next);
                break;
            }
            case 2:
                if (YtmAuth::isSignedIn()) {
                    signOutAccount();
                } else {
                    startLoginPortal();
                }
                return;
            case 3:
                startLoginPortal();
                return;
            case 4:
                m_settings.authUser = (m_settings.authUser + 1) % 4;
                YtmAuth::setAuthUser(m_settings.authUser);
                SdLibrary::saveSettings(m_settings);
                m_playlists.clear();
                m_homeTracks.clear();
                m_statusBanner = "AuthUser set to " + std::to_string(m_settings.authUser) + " (re-open Library)";
                m_statusTimerFrames = 180;
                return;
            case 5: m_settings.pocketModeEnabled = !m_settings.pocketModeEnabled; break;
            case 6: m_settings.pocketShoulderSkip = !m_settings.pocketShoulderSkip; break;
            case 7: m_settings.offlineOnly = !m_settings.offlineOnly; break;
            case 8: m_settings.shuffle = !m_settings.shuffle; break;
            case 9: m_settings.repeat = static_cast<RepeatMode>((static_cast<int>(m_settings.repeat) + 1) % 3); break;
            case 10: m_settings.accentIndex = (m_settings.accentIndex + 1) % 6; break;
            case 11: {
                NetJob job;
                job.type = NetJobType::ClearCache;
                if (enqueueJob(std::move(job)) != 0) {
                    m_statusBanner = "Clearing cache...";
                    m_statusTimerFrames = 150;
                }
                return;
            }
            default: break;
        }
        SdLibrary::saveSettings(m_settings);
        return;
    }

    if (m_activeTab == PivotTab::Library && !m_inPlaylistDetail) {
        if (!YtmAuth::isSignedIn()) {
            if (!m_loginPortal.isRunning()) {
                startLoginPortal();
            }
            return;
        }
        if (m_playlists.empty()) {
            loadLibraryPlaylists();
            return;
        }
        openPlaylist(m_selectedIndex);
        return;
    }

    if (m_activeTab == PivotTab::Home && m_homeTracks.empty()) {
        loadHomeFeed();
        return;
    }

    if (m_activeTab == PivotTab::Search && m_searchTracks.empty()) {
        triggerSearchKeyboard();
        return;
    }

    const auto* list = currentList();
    if (!list || list->empty()) return;
    if (m_selectedIndex < 0 || m_selectedIndex >= static_cast<int>(list->size())) return;

    playTrackFromList(*list, m_selectedIndex);
}

void App::playTrackFromList(const std::vector<Track>& list, int index) {
    if (index < 0 || index >= static_cast<int>(list.size())) return;
    if (&list != &m_queue) {
        m_queue = list;
    }
    m_queueIndex = index;
    playTrack(m_queue[m_queueIndex]);
}

void App::playTrack(Track track) {
    m_currentTrack = track;
    m_hasTrack = true;
    m_currentLyrics.clear();
    m_lyricsFetchedOnline = false;

    // If online track is not cached yet, buffer asynchronously on background worker
    if (track.localPath.empty() && track.source == TrackSource::YouTubeMusic) {
        if (m_settings.offlineOnly || !m_wifiConnected) {
            // Supersede any in-flight stream so its completion cannot play.
            m_activeStreamSeq = 0;
            m_netWorker.cancelStreamOnly();
            m_statusBanner = "Offline mode: track not cached on SD";
            m_statusTimerFrames = 180;
            return;
        }
        NetJob job;
        job.type = NetJobType::StreamTrack;
        job.track = track;
        m_activeStreamSeq = m_netWorker.enqueue(std::move(job));
        if (m_activeStreamSeq == 0) {
            m_statusBanner = "Could not queue stream (worker busy/off)";
            m_statusTimerFrames = 180;
        }
        return;
    }

    m_activeStreamSeq = 0;
    m_netWorker.cancelStreamOnly();
    startPlaybackLocal(track);
}

void App::startPlaybackLocal(const Track& track) {
    if (!m_player.playFile(track.localPath, track.format)) {
        m_statusBanner = "Playback failed (check audio format)";
        m_statusTimerFrames = 200;
        return;
    }

    m_statusBanner.clear();
    m_statusTimerFrames = 0;

    // Cover texture upload must stay on the render thread, but lyric file
    // IO/parse runs on the worker (FetchLyrics checks the local .lrc first).
    loadCoverArtLocal(track);
    enqueueLyricsIfNeeded();

    // Fetch uncached cover art in the background without blocking UI
    if (!m_coverArt.isLoaded() && track.source == TrackSource::YouTubeMusic &&
        !m_settings.offlineOnly && m_wifiConnected) {
        NetJob covJob;
        covJob.type = NetJobType::FetchCover;
        covJob.track = track;
        m_netWorker.enqueue(std::move(covJob));
    }
}

void App::nextTrack() {
    if (m_queue.empty()) return;
    if (m_settings.shuffle && m_queue.size() > 1) {
        int next = m_queueIndex;
        while (next == m_queueIndex) {
            next = rand() % static_cast<int>(m_queue.size());
        }
        m_queueIndex = next;
    } else {
        m_queueIndex++;
        if (m_queueIndex >= static_cast<int>(m_queue.size())) {
            if (m_settings.repeat == RepeatMode::All) {
                m_queueIndex = 0;
            } else {
                m_queueIndex = static_cast<int>(m_queue.size()) - 1;
                m_player.stop();
                return;
            }
        }
    }
    playTrack(m_queue[m_queueIndex]);
}

void App::prevTrack() {
    if (m_queue.empty()) return;
    if (m_player.getPositionSec() > 4.0) {
        playTrack(m_queue[std::max(0, m_queueIndex)]);
        return;
    }
    m_queueIndex = (m_queueIndex <= 0) ? static_cast<int>(m_queue.size()) - 1 : (m_queueIndex - 1);
    playTrack(m_queue[m_queueIndex]);
}

void App::triggerSearchKeyboard() {
    if (m_settings.offlineOnly) {
        m_statusBanner = "Disable Offline Only in Config to search";
        m_statusTimerFrames = 180;
        return;
    }
    if (!m_wifiConnected) {
        m_statusBanner = "No Wi-Fi connection";
        m_statusTimerFrames = 180;
        return;
    }

    SwkbdState swkbd;
    char buf[128] = {0};
    swkbdInit(&swkbd, SWKBD_TYPE_NORMAL, 2, sizeof(buf) - 1);
    swkbdSetHintText(&swkbd, "Search YouTube Music (song or artist)");
    swkbdSetInitialText(&swkbd, m_searchQuery.c_str());
    swkbdSetButton(&swkbd, SWKBD_BUTTON_LEFT, "Cancel", false);
    swkbdSetButton(&swkbd, SWKBD_BUTTON_RIGHT, "Search", true);

    SwkbdButton btn = swkbdInputText(&swkbd, buf, sizeof(buf));
    if (btn == SWKBD_BUTTON_RIGHT && buf[0] != '\0') {
        m_searchQuery = buf;
        NetJob job;
        job.type = NetJobType::SearchSongs;
        job.query = m_searchQuery;
        enqueueJob(std::move(job));
    }
}

void App::loadHomeFeed() {
    if (m_settings.offlineOnly || !m_wifiConnected) {
        m_statusBanner = "Connect to Wi-Fi to load YouTube Music";
        m_statusTimerFrames = 180;
        return;
    }
    NetJob job;
    job.type = NetJobType::FetchHomeFeed;
    enqueueJob(std::move(job));
}

void App::loadLibraryPlaylists() {
    if (!YtmAuth::isSignedIn()) {
        startLoginPortal();
        return;
    }
    if (m_settings.offlineOnly || !m_wifiConnected) {
        m_statusBanner = "Connect to Wi-Fi to sync playlists";
        m_statusTimerFrames = 180;
        return;
    }
    NetJob job;
    job.type = NetJobType::FetchLibraryPlaylists;
    enqueueJob(std::move(job));
}

void App::openPlaylist(int index) {
    if (index < 0 || index >= static_cast<int>(m_playlists.size())) return;
    if (m_settings.offlineOnly || !m_wifiConnected) {
        m_statusBanner = "Connect to Wi-Fi to open playlist";
        m_statusTimerFrames = 180;
        return;
    }
    const Playlist& pl = m_playlists[index];
    NetJob job;
    job.type = NetJobType::FetchPlaylistTracks;
    job.query = pl.browseId;
    job.title = pl.title;
    enqueueJob(std::move(job));
}

void App::downloadSelectedTrack() {
    const auto* list = currentList();
    if (!list || m_selectedIndex < 0 || m_selectedIndex >= static_cast<int>(list->size())) return;
    Track tr = (*list)[m_selectedIndex];
    if (tr.source != TrackSource::YouTubeMusic) {
        m_statusBanner = "Already saved on SD card";
        m_statusTimerFrames = 120;
        return;
    }
    if (m_settings.offlineOnly || !m_wifiConnected) {
        m_statusBanner = "Wi-Fi required to download";
        m_statusTimerFrames = 150;
        return;
    }
    NetJob job;
    job.type = NetJobType::DownloadTrack;
    job.track = tr;
    enqueueJob(std::move(job));
}

void App::downloadSelectedPlaylist() {
    if (!YtmAuth::isSignedIn() || m_selectedIndex < 0 ||
        m_selectedIndex >= static_cast<int>(m_playlists.size())) {
        return;
    }
    if (m_settings.offlineOnly || !m_wifiConnected) {
        m_statusBanner = "Wi-Fi required to download playlist";
        m_statusTimerFrames = 150;
        return;
    }
    const Playlist& pl = m_playlists[m_selectedIndex];
    NetJob job;
    job.type = NetJobType::DownloadPlaylist;
    job.query = pl.browseId;
    job.title = pl.title;
    enqueueJob(std::move(job));
}

void App::reloadAccount() {
    if (YtmAuth::loadFromSd()) {
        m_loginPortal.stop();
        m_playlists.clear();
        m_homeTracks.clear();
        m_inPlaylistDetail = false;
        m_statusBanner = "Signed in via SD cookies.txt";
        if (!m_settings.offlineOnly && m_wifiConnected) {
            loadLibraryPlaylists();
        }
    } else {
        m_statusBanner = "No valid cookies.txt on SD (press A for Wi-Fi Sign-In)";
    }
    m_statusTimerFrames = 200;
}

void App::loadCoverArtLocal(const Track& track) {
    m_coverArt.clear();

    // 1. Local MP3 embedded ID3v2 APIC JPEG art (works 100% offline)
    if (!track.localPath.empty() && track.format == AudioFormat::Mp3) {
        if (m_coverArt.loadFromMp3File(track.localPath)) {
            return;
        }
    }

    // 2. Cached JPEG thumbnail on SD card
    if (!track.id.empty()) {
        std::string cachedJpg = std::string(SdLibrary::kCacheDir) + "/" +
                                SdLibrary::sanitizeFilename(track.id) + ".jpg";
        m_coverArt.loadFromJpegFile(cachedJpg);
    }
}

void App::enqueueLyricsIfNeeded() {
    if (!m_hasTrack || !m_currentLyrics.empty() || m_lyricsFetchedOnline) return;
    // Offline still allows the worker job: it resolves local .lrc files
    // first and only touches the network for online tracks.
    if ((m_settings.offlineOnly || !m_wifiConnected) &&
        m_currentTrack.source == TrackSource::YouTubeMusic && m_currentTrack.localPath.empty()) {
        return;
    }
    NetJob job;
    job.type = NetJobType::FetchLyrics;
    job.track = m_currentTrack;
    if (m_netWorker.enqueue(std::move(job)) != 0) {
        m_lyricsFetchedOnline = true; // latch only after acceptance
    }
}

uint32_t App::enqueueJob(NetJob job) {
    uint32_t seq = m_netWorker.enqueue(std::move(job));
    if (seq == 0) {
        m_statusBanner = "Busy — try again in a moment";
        m_statusTimerFrames = 150;
    }
    return seq;
}

uint32_t App::enqueueSdScan() {
    NetJob job;
    job.type = NetJobType::ScanSdLibrary;
    return m_netWorker.enqueue(std::move(job));
}

void App::setCacheSizeLabel(uint64_t bytes) {
    char buf[24];
    if (bytes >= 1024ULL * 1024ULL) {
        snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        snprintf(buf, sizeof(buf), "%u KB", static_cast<unsigned>(bytes / 1024ULL));
    } else {
        snprintf(buf, sizeof(buf), "0 KB");
    }
    m_cacheSizeLabel = buf;
    m_cacheDirty = false;
}

void App::refreshCacheSizeLabel() {
    NetJob job;
    job.type = NetJobType::FetchCacheSize;
    m_netWorker.enqueue(std::move(job));
}

const std::vector<Track>* App::currentList() const {
    switch (m_activeTab) {
        case PivotTab::Queue:   return &m_queue;
        case PivotTab::Home:    return &m_homeTracks;
        case PivotTab::Library: return m_inPlaylistDetail ? &m_playlistTracks : nullptr;
        case PivotTab::SdCard:  return &m_sdTracks;
        case PivotTab::Search:  return &m_searchTracks;
        default:                return nullptr;
    }
}

int App::currentListCount() const {
    if (m_activeTab == PivotTab::Settings) return 12;
    if (m_activeTab == PivotTab::Library && !m_inPlaylistDetail) {
        return YtmAuth::isSignedIn() ? static_cast<int>(m_playlists.size()) : 0;
    }
    const auto* list = currentList();
    return list ? static_cast<int>(list->size()) : 0;
}

void App::clampSelection() {
    int count = currentListCount();
    if (count <= 0) {
        m_selectedIndex = 0;
        m_scrollOffset = 0;
        return;
    }
    if (m_selectedIndex >= count) m_selectedIndex = count - 1;
    if (m_selectedIndex < 0) m_selectedIndex = 0;
    if (m_scrollOffset >= count) m_scrollOffset = count - 1;
    if (m_scrollOffset < 0) m_scrollOffset = 0;
}

} // namespace ytm

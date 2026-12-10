#pragma once

#include "models.hpp"
#include <3ds.h>
#include <array>
#include <atomic>
#include <string>

namespace ytm {

class AudioPlayer {
public:
    static constexpr int kVisBands = 7;

    AudioPlayer();
    ~AudioPlayer();

    AudioPlayer(const AudioPlayer&) = delete;
    AudioPlayer& operator=(const AudioPlayer&) = delete;

    bool init();
    void shutdown();

    bool playFile(const std::string& path, AudioFormat format);
    void stop();
    void setPaused(bool paused);
    void togglePause();
    void seekRelative(double deltaSec);

    bool isPlaying() const { return m_playing.load(); }
    bool isPaused() const { return m_paused.load(); }
    bool hasFinished() const { return m_finished.load(); }
    void clearFinished() { m_finished.store(false); }

    double getPositionSec() const;
    double getDurationSec() const;
    std::array<float, kVisBands> getVisualizerLevels() const;

private:
    static void threadEntry(void* arg);
    void decodeLoop();
    void requestStopLocked();
    void finishStopLocked();
    void updateVisualizer(const int16_t* samples, size_t stereoFrames);

    // Lifecycle flags below are main-thread-only (init/shutdown/playFile/stop
    // all run on the main thread); the decode thread touches only atomics.
    std::atomic<bool> m_initialized{false};
    std::atomic<bool> m_ndspReady{false};
    std::atomic<bool> m_mpg123Ready{false};
    Thread m_thread = nullptr;

    std::atomic<bool> m_running{false};
    std::atomic<bool> m_stopRequested{false};
    std::atomic<bool> m_playing{false};
    std::atomic<bool> m_paused{false};
    std::atomic<bool> m_finished{false};
    std::atomic<int> m_seekDeltaSec{0};

    std::atomic<int64_t> m_playedSamples{0};
    std::atomic<int64_t> m_totalSamples{0};
    std::atomic<int> m_sampleRate{48000};

    std::string m_currentPath;
    AudioFormat m_currentFormat = AudioFormat::Unknown;

    mutable LightLock m_apiLock{};
    mutable LightLock m_ndspLock{};
    mutable LightLock m_visLock{};
    std::array<float, kVisBands> m_visLevels{};

    static constexpr int kNumBuffers = 3;
    int16_t* m_pcmBuf[kNumBuffers] = {nullptr, nullptr, nullptr};
    ndspWaveBuf m_waveBuf[kNumBuffers]{};
};

} // namespace ytm

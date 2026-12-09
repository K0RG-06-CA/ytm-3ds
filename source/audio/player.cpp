#include "audio/player.hpp"
#include "audio/webm_opus.hpp"
#include "storage/sd_library.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <mpg123.h>
#include <opusfile.h>
#include <sys/stat.h>

namespace ytm {

namespace {

constexpr size_t kBufferFrames    = 4096;
constexpr size_t kBufferSamples   = kBufferFrames * 2;
constexpr size_t kBufferBytes     = kBufferSamples * sizeof(int16_t);
constexpr size_t kThreadStackSize = 64 * 1024;
constexpr int    kMinSampleRate   = 8000;
constexpr int    kMaxSampleRate   = 96000;
constexpr int    kMaxOpusHoles    = 16;

// Bounded join: 20 x 250ms = 5s. On failure the caller keeps ownership of
// the thread handle and must not free buffers/NDSP state it may still use.
bool joinThreadBounded(Thread t) {
    for (int i = 0; i < 20; ++i) {
        if (R_SUCCEEDED(threadJoin(t, 250ULL * 1000ULL * 1000ULL))) return true;
    }
    return false;
}

struct WavDecoder {
    FILE* fp = nullptr;
    int sampleRate = 44100;
    int channels = 2;
    int bitsPerSample = 16;
    long dataStart = 0;
    size_t dataBytes = 0;
    size_t bytesRead = 0;

    bool open(const std::string& path) {
        struct stat st {};
        if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 44) {
            return false;
        }
        int64_t fileSize = static_cast<int64_t>(st.st_size);

        fp = fopen(path.c_str(), "rb");
        if (!fp) return false;

        char header[12];
        if (fread(header, 1, 12, fp) != 12 || memcmp(header, "RIFF", 4) != 0 || memcmp(header + 8, "WAVE", 4) != 0) {
            close();
            return false;
        }
        bool gotFmt = false;
        bool gotData = false;
        while (!gotData) {
            char chunkId[4];
            uint32_t chunkSize = 0;
            if (fread(chunkId, 1, 4, fp) != 4 || fread(&chunkSize, 4, 1, fp) != 1) break;
            if (chunkSize >= 0x7FFFFFFFu) {
                close();
                return false;
            }
            uint32_t paddedSkip = chunkSize + (chunkSize & 1u);

            if (memcmp(chunkId, "fmt ", 4) == 0 && chunkSize >= 16) {
                uint16_t audioFmt = 0, ch = 0, bps = 0;
                uint32_t sr = 0;
                if (fread(&audioFmt, 2, 1, fp) != 1 ||
                    fread(&ch, 2, 1, fp) != 1 ||
                    fread(&sr, 4, 1, fp) != 1 ||
                    fseek(fp, 6, SEEK_CUR) != 0 ||
                    fread(&bps, 2, 1, fp) != 1) {
                    close();
                    return false;
                }
                uint32_t extra = paddedSkip - 16;
                if (extra > 0 && fseek(fp, static_cast<long>(extra), SEEK_CUR) != 0) {
                    close();
                    return false;
                }
                if (audioFmt != 1 || bps != 16 || (ch != 1 && ch != 2) ||
                    sr < static_cast<uint32_t>(kMinSampleRate) || sr > static_cast<uint32_t>(kMaxSampleRate)) {
                    close();
                    return false;
                }
                channels = ch;
                sampleRate = static_cast<int>(sr);
                bitsPerSample = bps;
                gotFmt = true;
            } else if (memcmp(chunkId, "data", 4) == 0) {
                long pos = ftell(fp);
                if (pos < 0 || pos >= fileSize) {
                    close();
                    return false;
                }
                dataStart = pos;
                int64_t avail = fileSize - static_cast<int64_t>(dataStart);
                int64_t maxSafe = static_cast<int64_t>(std::numeric_limits<long>::max()) - static_cast<int64_t>(dataStart);
                int64_t clamped = std::min<int64_t>({static_cast<int64_t>(chunkSize), avail, maxSafe});
                if (clamped <= 0) {
                    close();
                    return false;
                }
                dataBytes = static_cast<size_t>(clamped);
                gotData = true;
            } else {
                if (fseek(fp, static_cast<long>(paddedSkip), SEEK_CUR) != 0) break;
            }
        }
        if (!gotFmt || !gotData) {
            close();
            return false;
        }
        return true;
    }

    size_t readStereoFrames(int16_t* dst, size_t maxFrames) {
        if (!fp || !dst || bytesRead >= dataBytes) return 0;
        size_t bytesPerFrame = static_cast<size_t>(channels) * sizeof(int16_t);
        size_t remFrames = (dataBytes - bytesRead) / bytesPerFrame;
        size_t toRead = std::min(maxFrames, remFrames);
        if (toRead == 0) return 0;

        if (channels == 2) {
            size_t n = fread(dst, bytesPerFrame, toRead, fp);
            bytesRead += n * bytesPerFrame;
            return n;
        } else {
            size_t n = fread(dst, sizeof(int16_t), toRead, fp);
            bytesRead += n * sizeof(int16_t);
            for (size_t i = n; i > 0; --i) {
                int16_t s = dst[i - 1];
                dst[(i - 1) * 2] = s;
                dst[(i - 1) * 2 + 1] = s;
            }
            return n;
        }
    }

    bool seekFrames(int64_t frame) {
        if (!fp) return false;
        size_t bytesPerFrame = static_cast<size_t>(channels) * sizeof(int16_t);
        int64_t maxF = static_cast<int64_t>(dataBytes / bytesPerFrame);
        if (frame < 0) frame = 0;
        if (frame > maxF) frame = maxF;
        size_t newOffset = static_cast<size_t>(frame) * bytesPerFrame;
        long targetPos = dataStart + static_cast<long>(newOffset);
        if (targetPos < dataStart || fseek(fp, targetPos, SEEK_SET) != 0) {
            return false;
        }
        bytesRead = newOffset;
        return true;
    }

    int64_t totalFrames() const {
        return static_cast<int64_t>(dataBytes / (static_cast<size_t>(channels) * sizeof(int16_t)));
    }

    void close() {
        if (fp) {
            fclose(fp);
            fp = nullptr;
        }
    }
};

} // namespace

AudioPlayer::AudioPlayer() {
    LightLock_Init(&m_apiLock);
    LightLock_Init(&m_ndspLock);
    LightLock_Init(&m_visLock);
    m_visLevels.fill(0.0f);
}

AudioPlayer::~AudioPlayer() {
    shutdown();
    // Last resort: never destroy this object while its decode thread may
    // still dereference it. Normal paths join with a bound first.
    if (m_thread) {
        threadJoin(m_thread, U64_MAX);
        threadFree(m_thread);
        m_thread = nullptr;
    }
}

bool AudioPlayer::init() {
    LightLock_Lock(&m_apiLock);
    if (m_initialized.load()) {
        bool ok = m_ndspReady.load() && m_pcmBuf[0] && m_pcmBuf[1] && m_pcmBuf[2];
        LightLock_Unlock(&m_apiLock);
        return ok;
    }

    if (mpg123_init() == MPG123_OK) {
        m_mpg123Ready.store(true);
    }

    for (int i = 0; i < kNumBuffers; ++i) {
        m_pcmBuf[i] = static_cast<int16_t*>(linearAlloc(kBufferBytes));
        if (!m_pcmBuf[i]) {
            for (int j = 0; j < i; ++j) {
                linearFree(m_pcmBuf[j]);
                m_pcmBuf[j] = nullptr;
            }
            if (m_mpg123Ready.load()) { mpg123_exit(); m_mpg123Ready.store(false); }
            LightLock_Unlock(&m_apiLock);
            return false;
        }
        memset(&m_waveBuf[i], 0, sizeof(ndspWaveBuf));
        m_waveBuf[i].data_vaddr = m_pcmBuf[i];
        m_waveBuf[i].status = NDSP_WBUF_DONE;
    }

    if (R_FAILED(ndspInit())) {
        for (int i = 0; i < kNumBuffers; ++i) {
            linearFree(m_pcmBuf[i]);
            m_pcmBuf[i] = nullptr;
        }
        if (m_mpg123Ready.load()) { mpg123_exit(); m_mpg123Ready.store(false); }
        LightLock_Unlock(&m_apiLock);
        return false;
    }

    m_ndspReady.store(true);
    LightLock_Lock(&m_ndspLock);
    ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    ndspChnReset(0);
    ndspChnSetInterp(0, NDSP_INTERP_LINEAR);
    ndspChnSetFormat(0, NDSP_FORMAT_STEREO_PCM16);
    float mix[12] = {1.0f, 1.0f, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    ndspChnSetMix(0, mix);
    LightLock_Unlock(&m_ndspLock);

    m_initialized.store(true);
    LightLock_Unlock(&m_apiLock);
    return true;
}

void AudioPlayer::shutdown() {
    LightLock_Lock(&m_apiLock);
    requestStopLocked();
    Thread oldThread = m_thread;
    m_thread = nullptr;
    LightLock_Unlock(&m_apiLock);
    if (oldThread) {
        if (!joinThreadBounded(oldThread)) {
            // Thread may still use buffers/NDSP: abandon teardown of this
            // player entirely rather than freeing under a live thread.
            LightLock_Lock(&m_apiLock);
            m_thread = oldThread;
            LightLock_Unlock(&m_apiLock);
            return;
        }
        threadFree(oldThread);
    }
    LightLock_Lock(&m_apiLock);
    finishStopLocked();
    for (int i = 0; i < kNumBuffers; ++i) {
        if (m_pcmBuf[i]) {
            linearFree(m_pcmBuf[i]);
            m_pcmBuf[i] = nullptr;
        }
    }
    if (m_ndspReady.load()) {
        ndspExit();
        m_ndspReady.store(false);
    }
    if (m_mpg123Ready.load()) {
        mpg123_exit();
        m_mpg123Ready.store(false);
    }
    m_initialized.store(false);
    LightLock_Unlock(&m_apiLock);
}

bool AudioPlayer::playFile(const std::string& path, AudioFormat format) {
    LightLock_Lock(&m_apiLock);
    if (!m_initialized.load() || !m_ndspReady.load() || !m_pcmBuf[0] || !m_pcmBuf[1] || !m_pcmBuf[2]) {
        LightLock_Unlock(&m_apiLock);
        return false;
    }
    // Request stop without holding m_apiLock across threadJoin: the audio
    // thread only needs atomics and m_ndspLock, so other API calls stay live
    // while the old decoder winds down. Only the main thread calls playFile.
    m_stopRequested.store(true);
    m_paused.store(false);
    if (m_ndspReady.load()) {
        LightLock_Lock(&m_ndspLock);
        ndspChnSetPaused(0, false);
        LightLock_Unlock(&m_ndspLock);
    }
    Thread oldThread = m_thread;
    m_thread = nullptr;
    LightLock_Unlock(&m_apiLock);
    if (oldThread) {
        if (!joinThreadBounded(oldThread)) {
            LightLock_Lock(&m_apiLock);
            m_thread = oldThread;
            LightLock_Unlock(&m_apiLock);
            return false;
        }
        threadFree(oldThread);
        if (m_ndspReady.load()) {
            LightLock_Lock(&m_ndspLock);
            ndspChnWaveBufClear(0);
            LightLock_Unlock(&m_ndspLock);
        }
    }
    LightLock_Lock(&m_apiLock);
    if (!m_initialized.load() || !m_ndspReady.load() || !m_pcmBuf[0] || !m_pcmBuf[1] || !m_pcmBuf[2]) {
        LightLock_Unlock(&m_apiLock);
        return false;
    }
    m_running.store(false);
    m_playing.store(false);
    m_playedSamples.store(0);
    LightLock_Lock(&m_visLock);
    m_visLevels.fill(0.0f);
    LightLock_Unlock(&m_visLock);

    m_currentPath = path;
    m_currentFormat = (format == AudioFormat::Unknown) ? SdLibrary::detectFormat(path) : format;
    if (m_currentFormat == AudioFormat::Unknown) {
        LightLock_Unlock(&m_apiLock);
        return false;
    }

    m_stopRequested.store(false);
    m_paused.store(false);
    m_finished.store(false);
    m_seekDeltaSec.store(0);
    m_playedSamples.store(0);
    m_totalSamples.store(0);
    m_running.store(true);
    m_playing.store(true);

    s32 prio = 0x30;
    if (R_FAILED(svcGetThreadPriority(&prio, CUR_THREAD_HANDLE))) {
        prio = 0x30;
    }
    s32 audioPrio = std::max<s32>(0x18, prio - 1);
    m_thread = threadCreate(AudioPlayer::threadEntry, this, kThreadStackSize, audioPrio, -2, false);
    if (!m_thread) {
        m_running.store(false);
        m_playing.store(false);
        LightLock_Unlock(&m_apiLock);
        return false;
    }
    LightLock_Unlock(&m_apiLock);
    return true;
}

void AudioPlayer::stop() {
    LightLock_Lock(&m_apiLock);
    requestStopLocked();
    Thread oldThread = m_thread;
    m_thread = nullptr;
    LightLock_Unlock(&m_apiLock);
    if (oldThread) {
        if (!joinThreadBounded(oldThread)) {
            LightLock_Lock(&m_apiLock);
            m_thread = oldThread;
            LightLock_Unlock(&m_apiLock);
            return;
        }
        threadFree(oldThread);
    }
    LightLock_Lock(&m_apiLock);
    finishStopLocked();
    LightLock_Unlock(&m_apiLock);
}

void AudioPlayer::requestStopLocked() {
    m_stopRequested.store(true);
    m_paused.store(false);
    if (m_ndspReady.load()) {
        LightLock_Lock(&m_ndspLock);
        ndspChnSetPaused(0, false);
        LightLock_Unlock(&m_ndspLock);
    }
}

void AudioPlayer::finishStopLocked() {
    if (m_ndspReady.load()) {
        LightLock_Lock(&m_ndspLock);
        ndspChnWaveBufClear(0);
        LightLock_Unlock(&m_ndspLock);
    }
    m_running.store(false);
    m_playing.store(false);
    m_playedSamples.store(0);
    LightLock_Lock(&m_visLock);
    m_visLevels.fill(0.0f);
    LightLock_Unlock(&m_visLock);
}

void AudioPlayer::setPaused(bool paused) {
    if (!m_playing.load()) return;
    m_paused.store(paused);
    if (m_ndspReady.load()) {
        LightLock_Lock(&m_ndspLock);
        ndspChnSetPaused(0, paused);
        LightLock_Unlock(&m_ndspLock);
    }
}

void AudioPlayer::togglePause() {
    setPaused(!m_paused.load());
}

void AudioPlayer::seekRelative(double deltaSec) {
    if (!m_playing.load() || !std::isfinite(deltaSec)) return;
    double clamped = std::max(-3600.0, std::min(3600.0, deltaSec));
    int add = static_cast<int>(clamped);
    // Saturating accumulate: repeated seeks cannot overflow the int.
    int cur = m_seekDeltaSec.load();
    while (true) {
        int next = cur + add;
        if (next > 3600) next = 3600;
        if (next < -3600) next = -3600;
        if (m_seekDeltaSec.compare_exchange_weak(cur, next)) break;
    }
}

double AudioPlayer::getPositionSec() const {
    int sr = m_sampleRate.load();
    if (sr <= 0) return 0.0;
    return static_cast<double>(m_playedSamples.load()) / static_cast<double>(sr);
}

double AudioPlayer::getDurationSec() const {
    int sr = m_sampleRate.load();
    if (sr <= 0) return 0.0;
    return static_cast<double>(m_totalSamples.load()) / static_cast<double>(sr);
}

std::array<float, AudioPlayer::kVisBands> AudioPlayer::getVisualizerLevels() const {
    LightLock_Lock(&m_visLock);
    auto copy = m_visLevels;
    LightLock_Unlock(&m_visLock);
    return copy;
}

void AudioPlayer::updateVisualizer(const int16_t* samples, size_t stereoFrames) {
    if (!samples || stereoFrames == 0) return;

    // 7-band Goertzel frequency analyzer (60Hz, 170Hz, 400Hz, 1kHz, 2.5kHz, 6kHz, 12kHz)
    static constexpr float kBandFreqs[kVisBands] = {
        60.0f, 170.0f, 400.0f, 1000.0f, 2500.0f, 6000.0f, 12000.0f
    };
    static constexpr float kBandGain[kVisBands] = {
        1.15f, 1.35f, 1.55f, 1.85f, 2.25f, 2.75f, 3.20f
    };

    int sr = std::max(8000, m_sampleRate.load());
    constexpr size_t kWindow = 128;
    size_t step = std::max<size_t>(1, stereoFrames / kWindow);
    size_t count = std::min(kWindow, stereoFrames / step);
    if (count < 16) return;

    float mono[kWindow];
    for (size_t i = 0; i < count; ++i) {
        size_t idx = i * step * 2;
        float l = static_cast<float>(samples[idx]) * (1.0f / 32768.0f);
        float r = static_cast<float>(samples[idx + 1]) * (1.0f / 32768.0f);
        mono[i] = 0.5f * (l + r);
    }

    float effSr = static_cast<float>(sr) / static_cast<float>(step);
    std::array<float, kVisBands> bands{};
    for (int b = 0; b < kVisBands; ++b) {
        float freq = std::min(kBandFreqs[b], effSr * 0.45f);
        float omega = 2.0f * 3.14159265f * freq / effSr;
        float coeff = 2.0f * std::cos(omega);
        float s0 = 0.0f, s1 = 0.0f, s2 = 0.0f;
        for (size_t i = 0; i < count; ++i) {
            s0 = mono[i] + coeff * s1 - s2;
            s2 = s1;
            s1 = s0;
        }
        float power = std::max(0.0f, s1 * s1 + s2 * s2 - coeff * s1 * s2);
        float mag = std::sqrt(power) / (static_cast<float>(count) * 0.5f);
        // Gentle log-like compression for lively visual range
        float level = std::sqrt(std::max(0.0f, mag * kBandGain[b]));
        bands[b] = std::min(1.0f, std::max(0.08f, level));
    }

    LightLock_Lock(&m_visLock);
    for (int b = 0; b < kVisBands; ++b) {
        m_visLevels[b] = m_visLevels[b] * 0.40f + bands[b] * 0.60f;
    }
    LightLock_Unlock(&m_visLock);
}

void AudioPlayer::threadEntry(void* arg) {
    static_cast<AudioPlayer*>(arg)->decodeLoop();
}

void AudioPlayer::decodeLoop() {
    if (!m_pcmBuf[0] || !m_pcmBuf[1] || !m_pcmBuf[2]) {
        m_playing.store(false);
        m_running.store(false);
        return;
    }

    mpg123_handle* mh = nullptr;
    OggOpusFile* of = nullptr;
    WebmOpusDecoder webm;
    WavDecoder wav;

    int sampleRate = 48000;
    int64_t totalFrames = 0;
    bool opened = false;

    if (m_currentFormat == AudioFormat::Mp3 && m_mpg123Ready.load()) {
        int err = 0;
        mh = mpg123_new(nullptr, &err);
        if (mh && mpg123_param(mh, MPG123_ADD_FLAGS, MPG123_FORCE_STEREO, 0.0) != MPG123_OK) {
            mpg123_delete(mh);
            mh = nullptr;
        }
        if (mh) {
            // Force stereo S16 output BEFORE opening so format negotiation is guaranteed
            mpg123_format_none(mh);
            static constexpr long kRates[] = {8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000};
            for (long r : kRates) {
                mpg123_format(mh, r, MPG123_STEREO, MPG123_ENC_SIGNED_16);
            }
            if (mpg123_open(mh, m_currentPath.c_str()) == MPG123_OK) {
                long rate = 0;
                int channels = 0, enc = 0;
                if (mpg123_getformat(mh, &rate, &channels, &enc) == MPG123_OK &&
                    channels == 2 && enc == MPG123_ENC_SIGNED_16 &&
                    rate >= kMinSampleRate && rate <= kMaxSampleRate) {
                    sampleRate = static_cast<int>(rate);
                    off_t len = mpg123_length(mh);
                    totalFrames = (len > 0) ? static_cast<int64_t>(len) : 0;
                    opened = true;
                }
            }
        }
    } else if (m_currentFormat == AudioFormat::Opus) {
        if (WebmOpusDecoder::isWebmFile(m_currentPath)) {
            if (webm.open(m_currentPath)) {
                sampleRate = webm.sampleRate();
                totalFrames = webm.totalFrames();
                opened = true;
            }
        } else {
            int err = 0;
            of = op_open_file(m_currentPath.c_str(), &err);
            if (of) {
                sampleRate = 48000;
                ogg_int64_t tot = op_pcm_total(of, -1);
                totalFrames = (tot > 0) ? static_cast<int64_t>(tot) : 0;
                opened = true;
            } else if (webm.open(m_currentPath)) {
                sampleRate = webm.sampleRate();
                totalFrames = webm.totalFrames();
                opened = true;
            }
        }
    } else if (m_currentFormat == AudioFormat::Wav) {
        if (wav.open(m_currentPath)) {
            sampleRate = wav.sampleRate;
            totalFrames = wav.totalFrames();
            opened = true;
        }
    }

    if (!opened) {
        if (mh) { mpg123_close(mh); mpg123_delete(mh); }
        if (of) op_free(of);
        webm.close();
        wav.close();
        m_playing.store(false);
        m_running.store(false);
        return;
    }

    m_sampleRate.store(sampleRate);
    m_totalSamples.store(totalFrames);

    LightLock_Lock(&m_ndspLock);
    ndspChnWaveBufClear(0);
    ndspChnSetRate(0, static_cast<float>(sampleRate));
    ndspChnSetFormat(0, NDSP_FORMAT_STEREO_PCM16);
    ndspChnSetPaused(0, m_paused.load());
    LightLock_Unlock(&m_ndspLock);

    for (int i = 0; i < kNumBuffers; ++i) {
        __atomic_store_n(&m_waveBuf[i].status, static_cast<u8>(NDSP_WBUF_DONE), __ATOMIC_RELEASE);
    }

    int curBuf = 0;
    bool eof = false;
    int consecutiveHoles = 0;

    while (!m_stopRequested.load() && !eof) {
        if (m_paused.load()) {
            svcSleepThread(15 * 1000 * 1000);
            continue;
        }

        // Handle pending relative seek with overflow-safe 64-bit arithmetic
        int delta = m_seekDeltaSec.exchange(0);
        if (delta != 0) {
            int64_t deltaSamples = static_cast<int64_t>(delta) * static_cast<int64_t>(sampleRate);
            int64_t cur = m_playedSamples.load();
            int64_t target = (deltaSamples < 0 && cur < -deltaSamples) ? 0 : (cur + deltaSamples);
            if (target < 0) target = 0;
            if (totalFrames > 0 && target > totalFrames) target = totalFrames;

            if (mh) {
                int64_t maxOff = static_cast<int64_t>(std::numeric_limits<off_t>::max());
                off_t seekTarget = static_cast<off_t>(std::min(target, maxOff));
                off_t actual = mpg123_seek(mh, seekTarget, SEEK_SET);
                if (actual >= 0) m_playedSamples.store(static_cast<int64_t>(actual));
            } else if (of) {
                if (op_pcm_seek(of, static_cast<ogg_int64_t>(target)) == 0) {
                    m_playedSamples.store(target);
                }
            } else if (webm.isOpen()) {
                int64_t actual = target;
                if (webm.seekFrames(target, &actual)) {
                    m_playedSamples.store(actual);
                }
            } else if (wav.fp) {
                if (wav.seekFrames(target)) {
                    m_playedSamples.store(target);
                }
            }
        }

        if (__atomic_load_n(&m_waveBuf[curBuf].status, __ATOMIC_ACQUIRE) != NDSP_WBUF_DONE) {
            svcSleepThread(5 * 1000 * 1000);
            continue;
        }

        size_t framesDecoded = 0;
        if (mh) {
            size_t doneBytes = 0;
            int r = mpg123_read(mh, reinterpret_cast<unsigned char*>(m_pcmBuf[curBuf]), kBufferBytes, &doneBytes);
            if (r == MPG123_NEW_FORMAT) {
                long newRate = 0;
                int ch = 0, enc = 0;
                if (mpg123_getformat(mh, &newRate, &ch, &enc) == MPG123_OK &&
                    ch == 2 && enc == MPG123_ENC_SIGNED_16 &&
                    newRate >= kMinSampleRate && newRate <= kMaxSampleRate) {
                    sampleRate = static_cast<int>(newRate);
                    m_sampleRate.store(sampleRate);
                    LightLock_Lock(&m_ndspLock);
                    ndspChnSetRate(0, static_cast<float>(sampleRate));
                    LightLock_Unlock(&m_ndspLock);
                } else {
                    eof = true;
                }
            } else if (r == MPG123_DONE || (r != MPG123_OK && doneBytes == 0)) {
                eof = true;
            }
            framesDecoded = doneBytes / (2 * sizeof(int16_t));
        } else if (of) {
            int r = op_read_stereo(of, m_pcmBuf[curBuf], static_cast<int>(kBufferFrames));
            if (r > 0 && static_cast<size_t>(r) <= kBufferFrames) {
                framesDecoded = static_cast<size_t>(r);
                consecutiveHoles = 0;
            } else if (r == OP_HOLE && ++consecutiveHoles <= kMaxOpusHoles) {
                continue; // Recoverable page discontinuity
            } else {
                eof = true;
            }
        } else if (webm.isOpen()) {
            framesDecoded = webm.readStereoFrames(m_pcmBuf[curBuf], kBufferFrames);
            if (framesDecoded == 0) eof = true;
        } else if (wav.fp) {
            framesDecoded = wav.readStereoFrames(m_pcmBuf[curBuf], kBufferFrames);
            if (framesDecoded == 0) eof = true;
        }

        if (framesDecoded > 0) {
            updateVisualizer(m_pcmBuf[curBuf], framesDecoded);
            {
                int64_t curPlayed = m_playedSamples.load();
                int64_t addPlayed = static_cast<int64_t>(framesDecoded);
                if (curPlayed <= INT64_MAX - addPlayed) {
                    m_playedSamples.fetch_add(addPlayed);
                } else {
                    m_playedSamples.store(INT64_MAX);
                }
            }

            memset(&m_waveBuf[curBuf], 0, sizeof(ndspWaveBuf));
            m_waveBuf[curBuf].data_vaddr = m_pcmBuf[curBuf];
            m_waveBuf[curBuf].nsamples = static_cast<u32>(framesDecoded);
            m_waveBuf[curBuf].looping = false;
            DSP_FlushDataCache(m_pcmBuf[curBuf], framesDecoded * 2 * sizeof(int16_t));

            LightLock_Lock(&m_ndspLock);
            ndspChnWaveBufAdd(0, &m_waveBuf[curBuf]);
            LightLock_Unlock(&m_ndspLock);
            curBuf = (curBuf + 1) % kNumBuffers;
        }
    }

    // Drain remaining DSP buffers using atomic acquire loads
    while (!m_stopRequested.load()) {
        bool allDone = true;
        for (int i = 0; i < kNumBuffers; ++i) {
            if (__atomic_load_n(&m_waveBuf[i].status, __ATOMIC_ACQUIRE) != NDSP_WBUF_DONE) {
                allDone = false;
                break;
            }
        }
        if (allDone) break;
        svcSleepThread(10 * 1000 * 1000);
    }

    if (mh) { mpg123_close(mh); mpg123_delete(mh); }
    if (of) op_free(of);
    webm.close();
    wav.close();

    bool naturalEnd = eof && !m_stopRequested.load();
    m_playing.store(false);
    m_running.store(false);
    if (naturalEnd) {
        m_finished.store(true);
    }
}

} // namespace ytm

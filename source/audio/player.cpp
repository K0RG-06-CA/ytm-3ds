#include "audio/player.hpp"
#include "storage/sd_library.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mpg123.h>
#include <opusfile.h>

namespace ytm {

namespace {

constexpr size_t kBufferFrames = 4096; // Stereo frames per DSP buffer (~85 ms @ 48 kHz)
constexpr size_t kBufferSamples = kBufferFrames * 2;
constexpr size_t kBufferBytes = kBufferSamples * sizeof(int16_t);
constexpr size_t kThreadStackSize = 64 * 1024;

struct WavDecoder {
    FILE* fp = nullptr;
    int sampleRate = 44100;
    int channels = 2;
    int bitsPerSample = 16;
    long dataStart = 0;
    size_t dataBytes = 0;
    size_t bytesRead = 0;

    bool open(const std::string& path) {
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
            if (chunkSize > 0x7FFFFFFFu) {
                close();
                return false;
            }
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
                if (chunkSize > 16 && fseek(fp, static_cast<long>(chunkSize - 16), SEEK_CUR) != 0) {
                    close();
                    return false;
                }
                if (audioFmt != 1 || bps != 16 || (ch != 1 && ch != 2) || sr < 8000 || sr > 96000) {
                    close();
                    return false;
                }
                channels = ch;
                sampleRate = static_cast<int>(sr);
                bitsPerSample = bps;
                gotFmt = true;
            } else if (memcmp(chunkId, "data", 4) == 0) {
                dataStart = ftell(fp);
                dataBytes = chunkSize;
                gotData = true;
            } else {
                if (fseek(fp, static_cast<long>(chunkSize), SEEK_CUR) != 0) break;
            }
        }
        if (!gotFmt || !gotData) {
            close();
            return false;
        }
        return true;
    }

    size_t readStereoFrames(int16_t* dst, size_t maxFrames) {
        if (!fp || bytesRead >= dataBytes) return 0;
        size_t bytesPerFrame = static_cast<size_t>(channels) * sizeof(int16_t);
        size_t remFrames = (dataBytes - bytesRead) / bytesPerFrame;
        size_t toRead = std::min(maxFrames, remFrames);
        if (toRead == 0) return 0;

        if (channels == 2) {
            size_t n = fread(dst, bytesPerFrame, toRead, fp);
            bytesRead += n * bytesPerFrame;
            return n;
        } else {
            // Mono -> duplicate to stereo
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

    void seekFrames(int64_t frame) {
        if (!fp) return;
        size_t bytesPerFrame = static_cast<size_t>(channels) * sizeof(int16_t);
        int64_t maxF = static_cast<int64_t>(dataBytes / bytesPerFrame);
        if (frame < 0) frame = 0;
        if (frame > maxF) frame = maxF;
        bytesRead = static_cast<size_t>(frame) * bytesPerFrame;
        fseek(fp, dataStart + static_cast<long>(bytesRead), SEEK_SET);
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
    LightLock_Init(&m_visLock);
    m_visLevels.fill(0.0f);
}

AudioPlayer::~AudioPlayer() {
    shutdown();
}

bool AudioPlayer::init() {
    if (m_initialized) return true;

    mpg123_init();

    if (R_SUCCEEDED(ndspInit())) {
        m_ndspReady = true;
        ndspSetOutputMode(NDSP_OUTPUT_STEREO);
        ndspChnReset(0);
        ndspChnSetInterp(0, NDSP_INTERP_LINEAR);
        ndspChnSetFormat(0, NDSP_FORMAT_STEREO_PCM16);
        float mix[12] = {1.0f, 1.0f, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        ndspChnSetMix(0, mix);
    }

    for (int i = 0; i < 2; ++i) {
        m_pcmBuf[i] = static_cast<int16_t*>(linearAlloc(kBufferBytes));
        memset(&m_waveBuf[i], 0, sizeof(ndspWaveBuf));
        m_waveBuf[i].data_vaddr = m_pcmBuf[i];
        m_waveBuf[i].status = NDSP_WBUF_DONE;
    }

    m_initialized = true;
    return m_ndspReady;
}

void AudioPlayer::shutdown() {
    stop();
    for (int i = 0; i < 2; ++i) {
        if (m_pcmBuf[i]) {
            linearFree(m_pcmBuf[i]);
            m_pcmBuf[i] = nullptr;
        }
    }
    if (m_ndspReady) {
        ndspExit();
        m_ndspReady = false;
    }
    if (m_initialized) {
        mpg123_exit();
        m_initialized = false;
    }
}

bool AudioPlayer::playFile(const std::string& path, AudioFormat format) {
    if (!m_initialized || !m_ndspReady) return false;
    stop();

    m_currentPath = path;
    m_currentFormat = (format == AudioFormat::Unknown) ? SdLibrary::detectFormat(path) : format;
    if (m_currentFormat == AudioFormat::Unknown) return false;

    m_stopRequested.store(false);
    m_paused.store(false);
    m_finished.store(false);
    m_seekDeltaSec.store(0);
    m_playedSamples.store(0);
    m_totalSamples.store(0);
    m_running.store(true);
    m_playing.store(true);

    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    m_thread = threadCreate(AudioPlayer::threadEntry, this, kThreadStackSize, prio - 1, -2, false);
    if (!m_thread) {
        m_running.store(false);
        m_playing.store(false);
        return false;
    }
    return true;
}

void AudioPlayer::stop() {
    m_stopRequested.store(true);
    m_paused.store(false);
    if (m_ndspReady) {
        ndspChnSetPaused(0, false);
    }
    if (m_thread) {
        threadJoin(m_thread, U64_MAX);
        threadFree(m_thread);
        m_thread = nullptr;
    }
    if (m_ndspReady) {
        ndspChnWaveBufClear(0);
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
    if (m_ndspReady) {
        ndspChnSetPaused(0, paused);
    }
}

void AudioPlayer::togglePause() {
    setPaused(!m_paused.load());
}

void AudioPlayer::seekRelative(double deltaSec) {
    if (!m_playing.load()) return;
    m_seekDeltaSec.fetch_add(static_cast<int>(deltaSec));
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
    std::array<float, kVisBands> bands{};
    size_t slice = std::max<size_t>(1, stereoFrames / kVisBands);

    for (int b = 0; b < kVisBands; ++b) {
        double sum = 0.0;
        size_t start = static_cast<size_t>(b) * slice;
        size_t end = std::min(stereoFrames, start + slice);
        for (size_t i = start; i < end; i += 4) {
            float l = static_cast<float>(samples[i * 2]) / 32768.0f;
            float r = static_cast<float>(samples[i * 2 + 1]) / 32768.0f;
            sum += std::fabs(l) + std::fabs(r);
        }
        size_t count = std::max<size_t>(1, (end - start) / 4);
        float level = static_cast<float>(sum / (count * 2.0)) * 2.6f;
        bands[b] = std::min(1.0f, std::max(0.08f, level));
    }

    LightLock_Lock(&m_visLock);
    for (int b = 0; b < kVisBands; ++b) {
        m_visLevels[b] = m_visLevels[b] * 0.45f + bands[b] * 0.55f;
    }
    LightLock_Unlock(&m_visLock);
}

void AudioPlayer::threadEntry(void* arg) {
    static_cast<AudioPlayer*>(arg)->decodeLoop();
}

void AudioPlayer::decodeLoop() {
    mpg123_handle* mh = nullptr;
    OggOpusFile* of = nullptr;
    WavDecoder wav;

    int sampleRate = 48000;
    int64_t totalFrames = 0;
    bool opened = false;

    if (m_currentFormat == AudioFormat::Mp3) {
        int err = 0;
        mh = mpg123_new(nullptr, &err);
        if (mh && mpg123_open(mh, m_currentPath.c_str()) == MPG123_OK) {
            long rate = 0;
            int channels = 0, enc = 0;
            if (mpg123_getformat(mh, &rate, &channels, &enc) == MPG123_OK) {
                mpg123_format_none(mh);
                mpg123_format(mh, rate, MPG123_STEREO, MPG123_ENC_SIGNED_16);
                sampleRate = static_cast<int>(rate);
                off_t len = mpg123_length(mh);
                totalFrames = (len > 0) ? static_cast<int64_t>(len) : 0;
                opened = true;
            }
        }
    } else if (m_currentFormat == AudioFormat::Opus) {
        int err = 0;
        of = op_open_file(m_currentPath.c_str(), &err);
        if (of) {
            sampleRate = 48000;
            ogg_int64_t tot = op_pcm_total(of, -1);
            totalFrames = (tot > 0) ? static_cast<int64_t>(tot) : 0;
            opened = true;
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
        wav.close();
        m_playing.store(false);
        m_running.store(false);
        return;
    }

    m_sampleRate.store(sampleRate);
    m_totalSamples.store(totalFrames);

    ndspChnWaveBufClear(0);
    ndspChnSetRate(0, static_cast<float>(sampleRate));
    ndspChnSetFormat(0, NDSP_FORMAT_STEREO_PCM16);
    ndspChnSetPaused(0, false);

    for (int i = 0; i < 2; ++i) {
        m_waveBuf[i].status = NDSP_WBUF_DONE;
    }

    int curBuf = 0;
    bool eof = false;

    while (!m_stopRequested.load() && !eof) {
        if (m_paused.load()) {
            svcSleepThread(15 * 1000 * 1000);
            continue;
        }

        // Handle pending relative seek
        int delta = m_seekDeltaSec.exchange(0);
        if (delta != 0) {
            int64_t target = m_playedSamples.load() + static_cast<int64_t>(delta) * sampleRate;
            if (target < 0) target = 0;
            if (totalFrames > 0 && target > totalFrames) target = totalFrames;

            if (mh) {
                mpg123_seek(mh, static_cast<off_t>(target), SEEK_SET);
            } else if (of) {
                op_pcm_seek(of, static_cast<ogg_int64_t>(target));
            } else if (wav.fp) {
                wav.seekFrames(target);
            }
            m_playedSamples.store(target);
        }

        if (m_waveBuf[curBuf].status != NDSP_WBUF_DONE) {
            svcSleepThread(5 * 1000 * 1000);
            continue;
        }

        size_t framesDecoded = 0;
        if (mh) {
            size_t doneBytes = 0;
            int r = mpg123_read(mh, reinterpret_cast<unsigned char*>(m_pcmBuf[curBuf]), kBufferBytes, &doneBytes);
            framesDecoded = doneBytes / (2 * sizeof(int16_t));
            if (r == MPG123_DONE || (r != MPG123_OK && framesDecoded == 0)) {
                eof = true;
            }
        } else if (of) {
            int r = op_read_stereo(of, m_pcmBuf[curBuf], static_cast<int>(kBufferSamples));
            if (r > 0) {
                framesDecoded = static_cast<size_t>(r);
            } else {
                eof = true;
            }
        } else if (wav.fp) {
            framesDecoded = wav.readStereoFrames(m_pcmBuf[curBuf], kBufferFrames);
            if (framesDecoded == 0) eof = true;
        }

        if (framesDecoded > 0) {
            updateVisualizer(m_pcmBuf[curBuf], framesDecoded);
            m_playedSamples.fetch_add(static_cast<int64_t>(framesDecoded));

            memset(&m_waveBuf[curBuf], 0, sizeof(ndspWaveBuf));
            m_waveBuf[curBuf].data_vaddr = m_pcmBuf[curBuf];
            m_waveBuf[curBuf].nsamples = static_cast<u32>(framesDecoded);
            m_waveBuf[curBuf].looping = false;
            DSP_FlushDataCache(m_pcmBuf[curBuf], framesDecoded * 2 * sizeof(int16_t));
            ndspChnWaveBufAdd(0, &m_waveBuf[curBuf]);
            curBuf ^= 1;
        }
    }

    // Drain remaining DSP buffers if finished naturally
    while (!m_stopRequested.load() &&
           (m_waveBuf[0].status != NDSP_WBUF_DONE || m_waveBuf[1].status != NDSP_WBUF_DONE)) {
        svcSleepThread(10 * 1000 * 1000);
    }

    if (mh) { mpg123_close(mh); mpg123_delete(mh); }
    if (of) op_free(of);
    wav.close();

    bool naturalEnd = eof && !m_stopRequested.load();
    m_playing.store(false);
    m_running.store(false);
    if (naturalEnd) {
        m_finished.store(true);
    }
}

} // namespace ytm

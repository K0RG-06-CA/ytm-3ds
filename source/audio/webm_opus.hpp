#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

struct OpusDecoder;

namespace ytm {

// Streaming WebM/Matroska (EBML) demuxer + libopus stereo 48 kHz decoder.
// Handles YouTube Music adaptive audio/webm (A_OPUS) streams and local .webm files.
class WebmOpusDecoder {
public:
    WebmOpusDecoder() = default;
    ~WebmOpusDecoder();

    WebmOpusDecoder(const WebmOpusDecoder&) = delete;
    WebmOpusDecoder& operator=(const WebmOpusDecoder&) = delete;

    // Quickly checks whether a file begins with the EBML header (0x1A45DFA3).
    static bool isWebmFile(const std::string& path);

    // Lightweight metadata probe for duration (seconds) without creating a decoder.
    static bool probeDurationSec(const std::string& path, double& outDurationSec);

    bool open(const std::string& path);
    void close();
    bool isOpen() const { return m_fp != nullptr && m_dec != nullptr; }

    int sampleRate() const { return 48000; }
    int64_t totalFrames() const { return m_totalFrames; }

    // Decodes up to maxFrames stereo interleaved 16-bit PCM frames at 48 kHz.
    size_t readStereoFrames(int16_t* dst, size_t maxFrames);

    // Seeks near targetFrame (48 kHz) and updates outActualFrame on success.
    bool seekFrames(int64_t targetFrame, int64_t* outActualFrame = nullptr);

private:
    struct ClusterPoint {
        int64_t fileOffset = 0;
        int64_t timeMs = 0;
    };

    bool parseHeader();
    bool parseInfo(int64_t endPos);
    bool parseTracks(int64_t endPos);
    bool parseTrackEntry(int64_t endPos);
    bool readNextPacketIntoQueue();
    bool decodeBlockData(const uint8_t* data, size_t len);
    bool decodeSingleOpusPacket(const uint8_t* pkt, size_t len);
    void recordClusterPoint(int64_t offset, int64_t timeMs);

    FILE* m_fp = nullptr;
    OpusDecoder* m_dec = nullptr;
    int64_t m_fileSize = 0;
    int64_t m_segmentEnd = 0;
    int64_t m_firstClusterPos = -1;

    uint64_t m_timecodeScaleNs = 1000000ULL; // Default 1 ms
    double m_durationSec = 0.0;
    int64_t m_totalFrames = 0;

    uint64_t m_audioTrackNumber = 0;
    int m_preSkipSamples = 312;
    int m_preSkipRemaining = 0;

    int64_t m_curClusterEnd = -1;
    int64_t m_curClusterStart = -1;
    int64_t m_curClusterTimeMs = 0;
    int64_t m_curBlockGroupEnd = -1;

    std::vector<ClusterPoint> m_clusterIndex;
    std::vector<uint8_t> m_blockBuf;
    std::vector<int16_t> m_pcmQueue;
    size_t m_pcmQueuePos = 0;
};

} // namespace ytm

#include "audio/webm_opus.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <opus.h>
#include <sys/stat.h>

namespace ytm {

namespace {

// EBML / Matroska / WebM element IDs
constexpr uint32_t kIdEbml          = 0x1A45DFA3u;
constexpr uint32_t kIdSegment       = 0x18538067u;
constexpr uint32_t kIdInfo          = 0x1549A966u;
constexpr uint32_t kIdTimecodeScale = 0x2AD7B1u;
constexpr uint32_t kIdDuration      = 0x4489u;
constexpr uint32_t kIdTracks        = 0x1654AE6Bu;
constexpr uint32_t kIdTrackEntry    = 0xAEu;
constexpr uint32_t kIdTrackNumber   = 0xD7u;
constexpr uint32_t kIdCodecId       = 0x86u;
constexpr uint32_t kIdCodecPrivate  = 0x63A2u;
constexpr uint32_t kIdCodecDelay    = 0x56AAu;
constexpr uint32_t kIdCluster       = 0x1F43B675u;
constexpr uint32_t kIdTimecode      = 0xE7u;
constexpr uint32_t kIdSimpleBlock   = 0xA3u;
constexpr uint32_t kIdBlockGroup    = 0xA0u;
constexpr uint32_t kIdBlock         = 0xA1u;

constexpr size_t kMaxBlockBytes     = 256 * 1024;
constexpr size_t kMaxOpusPacket     = 64 * 1024;
constexpr size_t kMaxOpusFrameSmpl  = 5760; // 120 ms @ 48 kHz
constexpr size_t kMaxClusterIndex   = 4096;

bool readExact(FILE* fp, void* dst, size_t n) {
    return n == 0 || fread(dst, 1, n, fp) == n;
}

int64_t tellPos(FILE* fp) {
    return static_cast<int64_t>(ftello(fp));
}

bool seekPos(FILE* fp, int64_t pos) {
    if (pos < 0) return false;
    return fseeko(fp, static_cast<off_t>(pos), SEEK_SET) == 0;
}

bool readElementId(FILE* fp, uint32_t& outId) {
    int first = fgetc(fp);
    if (first == EOF) return false;
    uint8_t b0 = static_cast<uint8_t>(first);
    int len = 0;
    uint8_t mask = 0x80u;
    for (int i = 1; i <= 4; ++i) {
        if (b0 & mask) {
            len = i;
            break;
        }
        mask >>= 1;
    }
    if (len == 0) return false;

    uint32_t id = b0;
    for (int i = 1; i < len; ++i) {
        int c = fgetc(fp);
        if (c == EOF) return false;
        id = (id << 8) | static_cast<uint8_t>(c);
    }
    outId = id;
    return true;
}

bool readVintSize(FILE* fp, uint64_t& outSize, bool& outUnknown) {
    int first = fgetc(fp);
    if (first == EOF) return false;
    uint8_t b0 = static_cast<uint8_t>(first);
    int len = 0;
    uint8_t mask = 0x80u;
    for (int i = 1; i <= 8; ++i) {
        if (b0 & mask) {
            len = i;
            break;
        }
        mask >>= 1;
    }
    if (len == 0) return false;

    uint64_t val = static_cast<uint64_t>(b0 & (mask - 1u));
    uint64_t allOnes = static_cast<uint64_t>(mask - 1u);
    for (int i = 1; i < len; ++i) {
        int c = fgetc(fp);
        if (c == EOF) return false;
        val = (val << 8) | static_cast<uint8_t>(c);
        allOnes = (allOnes << 8) | 0xFFu;
    }
    outUnknown = (val == allOnes);
    outSize = val;
    return true;
}

bool readVintFromMem(const uint8_t* data, size_t len, size_t& pos, uint64_t& outVal) {
    if (pos >= len) return false;
    uint8_t b0 = data[pos++];
    int vlen = 0;
    uint8_t mask = 0x80u;
    for (int i = 1; i <= 8; ++i) {
        if (b0 & mask) {
            vlen = i;
            break;
        }
        mask >>= 1;
    }
    if (vlen == 0 || pos + static_cast<size_t>(vlen - 1) > len) return false;
    uint64_t val = static_cast<uint64_t>(b0 & (mask - 1u));
    for (int i = 1; i < vlen; ++i) {
        val = (val << 8) | data[pos++];
    }
    outVal = val;
    return true;
}

bool readSignedVintFromMem(const uint8_t* data, size_t len, size_t& pos, int64_t& outVal) {
    if (pos >= len) return false;
    uint8_t b0 = data[pos];
    int vlen = 0;
    uint8_t mask = 0x80u;
    for (int i = 1; i <= 8; ++i) {
        if (b0 & mask) {
            vlen = i;
            break;
        }
        mask >>= 1;
    }
    uint64_t raw = 0;
    if (!readVintFromMem(data, len, pos, raw) || vlen == 0) return false;
    // EBML signed VINT bias: 2^(7*len - 1) - 1
    int64_t bias = (1LL << (7 * vlen - 1)) - 1;
    outVal = static_cast<int64_t>(raw) - bias;
    return true;
}

bool readUintBE(FILE* fp, uint64_t byteLen, uint64_t& outVal) {
    if (byteLen == 0 || byteLen > 8) return false;
    uint8_t buf[8]{};
    if (!readExact(fp, buf, static_cast<size_t>(byteLen))) return false;
    uint64_t v = 0;
    for (uint64_t i = 0; i < byteLen; ++i) {
        v = (v << 8) | buf[i];
    }
    outVal = v;
    return true;
}

bool readFloatBE(FILE* fp, uint64_t byteLen, double& outVal) {
    if (byteLen == 4) {
        uint8_t b[4]{};
        if (!readExact(fp, b, 4)) return false;
        uint32_t u = (static_cast<uint32_t>(b[0]) << 24) |
                     (static_cast<uint32_t>(b[1]) << 16) |
                     (static_cast<uint32_t>(b[2]) << 8)  |
                      static_cast<uint32_t>(b[3]);
        float f = 0.0f;
        memcpy(&f, &u, sizeof(f));
        outVal = static_cast<double>(f);
        return std::isfinite(outVal);
    }
    if (byteLen == 8) {
        uint8_t b[8]{};
        if (!readExact(fp, b, 8)) return false;
        uint64_t u = 0;
        for (int i = 0; i < 8; ++i) u = (u << 8) | b[i];
        double d = 0.0;
        memcpy(&d, &u, sizeof(d));
        outVal = d;
        return std::isfinite(outVal);
    }
    return false;
}

int64_t clampEnd(int64_t start, uint64_t size, bool unknown, int64_t limit) {
    if (unknown) return limit;
    if (start >= limit) return limit;
    if (size > static_cast<uint64_t>(limit - start)) return limit;
    return start + static_cast<int64_t>(size);
}

// 128-bit products via 32-bit limbs (this ARM target has no __int128).
struct U128Pair {
    uint64_t hi;
    uint64_t lo;
};

U128Pair mulU64(uint64_t a, uint64_t b) {
    uint64_t aLo = a & 0xFFFFFFFFULL;
    uint64_t aHi = a >> 32;
    uint64_t bLo = b & 0xFFFFFFFFULL;
    uint64_t bHi = b >> 32;
    uint64_t p0 = aLo * bLo;
    uint64_t p1 = aLo * bHi;
    uint64_t p2 = aHi * bLo;
    uint64_t p3 = aHi * bHi;
    uint64_t mid = (p0 >> 32) + (p1 & 0xFFFFFFFFULL) + (p2 & 0xFFFFFFFFULL);
    U128Pair r;
    r.lo = (mid << 32) | (p0 & 0xFFFFFFFFULL);
    r.hi = p3 + (p1 >> 32) + (p2 >> 32) + (mid >> 32);
    return r;
}

// Divisor must fit 32 bits (all call sites use <= 48000, except 10^6).
U128Pair divU128ByU32(U128Pair n, uint64_t d) {
    uint64_t limb[4] = {n.hi >> 32, n.hi & 0xFFFFFFFFULL, n.lo >> 32, n.lo & 0xFFFFFFFFULL};
    uint64_t q[4] = {0, 0, 0, 0};
    uint64_t rem = 0;
    for (int i = 0; i < 4; ++i) {
        uint64_t cur = (rem << 32) | limb[i];
        q[i] = cur / d;
        rem = cur % d;
    }
    U128Pair r;
    r.hi = (q[0] << 32) | q[1];
    r.lo = (q[2] << 32) | q[3];
    return r;
}

uint64_t absI64(int64_t v) {
    return (v >= 0) ? static_cast<uint64_t>(v)
                    : static_cast<uint64_t>(-(v + 1)) + 1ULL;
}

int64_t tcToMs(uint64_t tc, uint64_t scaleNs) {
    if (scaleNs == 0) return 0;
    U128Pair q = divU128ByU32(mulU64(tc, scaleNs), 1000000ULL);
    if (q.hi != 0 || q.lo > static_cast<uint64_t>(INT64_MAX)) return INT64_MAX;
    return static_cast<int64_t>(q.lo);
}

int64_t mulDivSat(int64_t a, int64_t b, int64_t d) {
    if (d == 0) return 0;
    bool neg = (a < 0) != (b < 0) != (d < 0);
    uint64_t limit = neg ? (static_cast<uint64_t>(INT64_MAX) + 1ULL)
                         : static_cast<uint64_t>(INT64_MAX);
    U128Pair q = divU128ByU32(mulU64(absI64(a), absI64(b)), absI64(d));
    if (q.hi != 0 || q.lo > limit) return neg ? INT64_MIN : INT64_MAX;
    if (neg) {
        if (q.lo == static_cast<uint64_t>(INT64_MAX) + 1ULL) return INT64_MIN;
        return -static_cast<int64_t>(q.lo);
    }
    return static_cast<int64_t>(q.lo);
}

} // namespace

WebmOpusDecoder::~WebmOpusDecoder() {
    close();
}

bool WebmOpusDecoder::isWebmFile(const std::string& path) {
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) return false;
    uint8_t magic[4]{};
    bool ok = (fread(magic, 1, 4, fp) == 4 &&
               magic[0] == 0x1Au && magic[1] == 0x45u &&
               magic[2] == 0xDFu && magic[3] == 0xA3u);
    fclose(fp);
    return ok;
}

bool WebmOpusDecoder::probeDurationSec(const std::string& path, double& outDurationSec) {
    WebmOpusDecoder tmp;
    if (!tmp.open(path)) return false;
    outDurationSec = tmp.m_durationSec;
    return outDurationSec > 0.0;
}

bool WebmOpusDecoder::open(const std::string& path) {
    close();

    struct stat st {};
    if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 16) {
        return false;
    }
    m_fileSize = static_cast<int64_t>(st.st_size);

    m_fp = fopen(path.c_str(), "rb");
    if (!m_fp) return false;

    if (!parseHeader() || m_audioTrackNumber == 0 || m_firstClusterPos < 0) {
        close();
        return false;
    }

    int opusErr = OPUS_OK;
    // Always create stereo 48 kHz decoder; libopus automatically upmixes mono Opus frames to stereo.
    m_dec = opus_decoder_create(48000, 2, &opusErr);
    if (!m_dec || opusErr != OPUS_OK) {
        close();
        return false;
    }

    m_preSkipRemaining = m_preSkipSamples;
    m_curClusterStart = -1;
    m_curClusterEnd = -1;
    m_curBlockGroupEnd = -1;
    m_curClusterTimeMs = 0;
    m_pcmQueue.clear();
    m_pcmQueuePos = 0;
    m_clusterIndex.clear();

    if (!seekPos(m_fp, m_firstClusterPos)) {
        close();
        return false;
    }
    return true;
}

void WebmOpusDecoder::close() {
    if (m_dec) {
        opus_decoder_destroy(m_dec);
        m_dec = nullptr;
    }
    if (m_fp) {
        fclose(m_fp);
        m_fp = nullptr;
    }
    m_fileSize = 0;
    m_segmentEnd = 0;
    m_firstClusterPos = -1;
    m_timecodeScaleNs = 1000000ULL;
    m_durationSec = 0.0;
    m_totalFrames = 0;
    m_audioTrackNumber = 0;
    m_preSkipSamples = 312;
    m_preSkipRemaining = 0;
    m_curClusterStart = -1;
    m_curClusterEnd = -1;
    m_curBlockGroupEnd = -1;
    m_curClusterTimeMs = 0;
    m_clusterIndex.clear();
    m_blockBuf.clear();
    m_pcmQueue.clear();
    m_pcmQueuePos = 0;
}

bool WebmOpusDecoder::parseHeader() {
    uint32_t id = 0;
    uint64_t sz = 0;
    bool unknown = false;

    // 1. EBML Header
    if (!readElementId(m_fp, id) || id != kIdEbml || !readVintSize(m_fp, sz, unknown)) {
        return false;
    }
    int64_t ebmlEnd = clampEnd(tellPos(m_fp), sz, unknown, m_fileSize);
    if (!seekPos(m_fp, ebmlEnd)) return false;

    // 2. Segment element
    if (!readElementId(m_fp, id) || id != kIdSegment || !readVintSize(m_fp, sz, unknown)) {
        return false;
    }
    m_segmentEnd = clampEnd(tellPos(m_fp), sz, unknown, m_fileSize);

    // 3. Scan top-level Segment children until the first Cluster
    while (tellPos(m_fp) < m_segmentEnd) {
        int64_t elemStart = tellPos(m_fp);
        if (!readElementId(m_fp, id) || !readVintSize(m_fp, sz, unknown)) break;
        int64_t bodyStart = tellPos(m_fp);
        int64_t elemEnd = clampEnd(bodyStart, sz, unknown, m_segmentEnd);

        if (id == kIdInfo) {
            parseInfo(elemEnd);
            if (!seekPos(m_fp, elemEnd)) break;
        } else if (id == kIdTracks) {
            parseTracks(elemEnd);
            if (!seekPos(m_fp, elemEnd)) break;
        } else if (id == kIdCluster) {
            m_firstClusterPos = elemStart;
            break;
        } else {
            if (elemEnd <= bodyStart) break;
            if (!seekPos(m_fp, elemEnd)) break;
        }
    }

    if (m_durationSec > 0.0 && std::isfinite(m_durationSec) &&
        m_durationSec <= static_cast<double>(INT64_MAX / 2) / 48000.0) {
        m_totalFrames = static_cast<int64_t>(m_durationSec * 48000.0);
    } else {
        m_durationSec = 0.0;
        m_totalFrames = 0;
    }
    return true;
}

bool WebmOpusDecoder::parseInfo(int64_t endPos) {
    double rawDuration = 0.0;
    bool hasDuration = false;
    while (tellPos(m_fp) < endPos) {
        uint32_t id = 0;
        uint64_t sz = 0;
        bool unknown = false;
        if (!readElementId(m_fp, id) || !readVintSize(m_fp, sz, unknown)) break;
        int64_t bodyStart = tellPos(m_fp);
        int64_t elemEnd = clampEnd(bodyStart, sz, unknown, endPos);

        if (id == kIdTimecodeScale) {
            uint64_t scale = 0;
            if (readUintBE(m_fp, sz, scale) && scale > 0 && scale <= 1000000000ULL) {
                m_timecodeScaleNs = scale;
            }
        } else if (id == kIdDuration) {
            if (readFloatBE(m_fp, sz, rawDuration) && rawDuration > 0.0) {
                hasDuration = true;
            }
        }
        if (!seekPos(m_fp, elemEnd)) break;
    }
    if (hasDuration) {
        m_durationSec = rawDuration * (static_cast<double>(m_timecodeScaleNs) / 1e9);
    }
    return true;
}

bool WebmOpusDecoder::parseTracks(int64_t endPos) {
    while (tellPos(m_fp) < endPos) {
        uint32_t id = 0;
        uint64_t sz = 0;
        bool unknown = false;
        if (!readElementId(m_fp, id) || !readVintSize(m_fp, sz, unknown)) break;
        int64_t bodyStart = tellPos(m_fp);
        int64_t elemEnd = clampEnd(bodyStart, sz, unknown, endPos);

        if (id == kIdTrackEntry) {
            parseTrackEntry(elemEnd);
        }
        if (!seekPos(m_fp, elemEnd)) break;
    }
    return true;
}

bool WebmOpusDecoder::parseTrackEntry(int64_t endPos) {
    uint64_t trackNum = 0;
    std::string codecId;
    int preSkip = 312;
    bool gotDelay = false;

    while (tellPos(m_fp) < endPos) {
        uint32_t id = 0;
        uint64_t sz = 0;
        bool unknown = false;
        if (!readElementId(m_fp, id) || !readVintSize(m_fp, sz, unknown)) break;
        int64_t bodyStart = tellPos(m_fp);
        int64_t elemEnd = clampEnd(bodyStart, sz, unknown, endPos);

        if (id == kIdTrackNumber) {
            readUintBE(m_fp, sz, trackNum);
        } else if (id == kIdCodecId && sz > 0 && sz <= 64) {
            codecId.resize(static_cast<size_t>(sz));
            if (!readExact(m_fp, &codecId[0], static_cast<size_t>(sz))) codecId.clear();
        } else if (id == kIdCodecDelay) {
            uint64_t delayNs = 0;
            if (readUintBE(m_fp, sz, delayNs) && delayNs <= 1000000000ULL) {
                preSkip = static_cast<int>((delayNs * 48000ULL) / 1000000000ULL);
                gotDelay = true;
            }
        } else if (id == kIdCodecPrivate && sz >= 19 && sz <= 4096) {
            uint8_t head[19]{};
            if (readExact(m_fp, head, 19) && memcmp(head, "OpusHead", 8) == 0 && !gotDelay) {
                preSkip = static_cast<int>(head[10]) | (static_cast<int>(head[11]) << 8);
            }
        }
        if (!seekPos(m_fp, elemEnd)) break;
    }

    if (trackNum > 0 && codecId == "A_OPUS" && m_audioTrackNumber == 0) {
        m_audioTrackNumber = trackNum;
        m_preSkipSamples = std::max(0, std::min(preSkip, 48000));
    }
    return true;
}

void WebmOpusDecoder::recordClusterPoint(int64_t offset, int64_t timeMs) {
    if (m_clusterIndex.size() >= kMaxClusterIndex) return;
    if (!m_clusterIndex.empty() && m_clusterIndex.back().fileOffset >= offset) return;
    m_clusterIndex.push_back({offset, timeMs});
}

bool WebmOpusDecoder::decodeSingleOpusPacket(const uint8_t* pkt, size_t len) {
    if (!m_dec || !pkt || len == 0 || len > kMaxOpusPacket) return false;

    int16_t tmp[kMaxOpusFrameSmpl * 2];
    int decoded = opus_decode(m_dec, pkt, static_cast<opus_int32>(len), tmp,
                              static_cast<int>(kMaxOpusFrameSmpl), 0);
    if (decoded <= 0 || static_cast<size_t>(decoded) > kMaxOpusFrameSmpl) return false;

    int startFrame = 0;
    if (m_preSkipRemaining > 0) {
        int skip = std::min(decoded, m_preSkipRemaining);
        m_preSkipRemaining -= skip;
        startFrame = skip;
    }
    if (startFrame < decoded) {
        size_t keepSamples = static_cast<size_t>(decoded - startFrame) * 2;
        m_pcmQueue.insert(m_pcmQueue.end(),
                          tmp + static_cast<size_t>(startFrame) * 2,
                          tmp + static_cast<size_t>(startFrame) * 2 + keepSamples);
    }
    return true;
}

bool WebmOpusDecoder::decodeBlockData(const uint8_t* data, size_t len) {
    size_t pos = 0;
    uint64_t trackNum = 0;
    if (!readVintFromMem(data, len, pos, trackNum)) return false;
    if (pos + 3 > len) return false;
    // Skip relative timecode (2 bytes) + flags (1 byte)
    uint8_t flags = data[pos + 2];
    pos += 3;

    if (trackNum != m_audioTrackNumber) {
        return true; // Skip non-audio track blocks
    }

    uint8_t lacing = (flags >> 1) & 0x03u;
    if (lacing == 0) {
        return decodeSingleOpusPacket(data + pos, len - pos);
    }

    if (pos >= len) return false;
    size_t frameCount = static_cast<size_t>(data[pos++]) + 1;
    std::vector<size_t> frameSizes;
    frameSizes.reserve(frameCount);

    if (lacing == 1) {
        // Xiph lacing
        size_t sum = 0;
        for (size_t i = 0; i + 1 < frameCount; ++i) {
            size_t fsz = 0;
            while (pos < len) {
                uint8_t b = data[pos++];
                fsz += b;
                if (b < 255u) break;
            }
            frameSizes.push_back(fsz);
            sum += fsz;
        }
        if (pos + sum > len) return false;
        frameSizes.push_back(len - pos - sum);
    } else if (lacing == 2) {
        // Fixed-size lacing
        size_t rem = len - pos;
        if (frameCount == 0 || (rem % frameCount) != 0) return false;
        size_t each = rem / frameCount;
        for (size_t i = 0; i < frameCount; ++i) frameSizes.push_back(each);
    } else {
        // EBML lacing
        uint64_t firstSz = 0;
        if (!readVintFromMem(data, len, pos, firstSz)) return false;
        if (pos > len || firstSz > static_cast<uint64_t>(len - pos)) return false;
        frameSizes.push_back(static_cast<size_t>(firstSz));
        int64_t prevSz = static_cast<int64_t>(firstSz);
        size_t sum = static_cast<size_t>(firstSz);
        for (size_t i = 1; i + 1 < frameCount; ++i) {
            int64_t delta = 0;
            if (!readSignedVintFromMem(data, len, pos, delta)) return false;
            prevSz += delta;
            if (prevSz < 0 || pos > len || prevSz > static_cast<int64_t>(len - pos)) return false;
            if (static_cast<uint64_t>(prevSz) > static_cast<uint64_t>(len - sum)) return false;
            frameSizes.push_back(static_cast<size_t>(prevSz));
            sum += static_cast<size_t>(prevSz);
        }
        if (pos + sum > len) return false;
        frameSizes.push_back(len - pos - sum);
    }

    bool anyOk = false;
    for (size_t fsz : frameSizes) {
        if (pos + fsz > len) break;
        // Bound heap growth from one crafted max-frame laced block.
        if (m_pcmQueue.size() > 512 * 1024) break;
        if (decodeSingleOpusPacket(data + pos, fsz)) anyOk = true;
        pos += fsz;
    }
    return anyOk;
}

bool WebmOpusDecoder::readNextPacketIntoQueue() {
    m_pcmQueue.clear();
    m_pcmQueuePos = 0;

    while (tellPos(m_fp) < m_segmentEnd) {
        int64_t curPos = tellPos(m_fp);

        // Close finished BlockGroup
        if (m_curBlockGroupEnd >= 0 && curPos >= m_curBlockGroupEnd) {
            m_curBlockGroupEnd = -1;
        }

        // Close finished Cluster
        if (m_curClusterEnd >= 0 && curPos >= m_curClusterEnd) {
            m_curClusterEnd = -1;
            m_curClusterStart = -1;
        }

        int64_t elemStart = curPos;
        uint32_t id = 0;
        uint64_t sz = 0;
        bool unknown = false;
        if (!readElementId(m_fp, id) || !readVintSize(m_fp, sz, unknown)) {
            return false;
        }
        int64_t bodyStart = tellPos(m_fp);

        // If a new top-level Cluster appears while inside an unknown-length Cluster, close the old one
        if (id == kIdCluster) {
            m_curBlockGroupEnd = -1;
            m_curClusterStart = elemStart;
            m_curClusterEnd = clampEnd(bodyStart, sz, unknown, m_segmentEnd);
            continue;
        }

        int64_t containerLimit = (m_curBlockGroupEnd >= 0) ? m_curBlockGroupEnd
                               : (m_curClusterEnd >= 0)    ? m_curClusterEnd
                                                           : m_segmentEnd;
        int64_t elemEnd = clampEnd(bodyStart, sz, unknown, containerLimit);

        if (m_curClusterEnd < 0) {
            // Outside any Cluster: skip non-cluster top-level elements (Cues, SeekHead, Tags, etc.)
            if (elemEnd <= bodyStart) return false;
            if (!seekPos(m_fp, elemEnd)) return false;
            continue;
        }

        if (id == kIdTimecode && m_curBlockGroupEnd < 0) {
            uint64_t tc = 0;
            if (readUintBE(m_fp, sz, tc)) {
                m_curClusterTimeMs = tcToMs(tc, m_timecodeScaleNs);
                if (m_curClusterStart >= 0) {
                    recordClusterPoint(m_curClusterStart, m_curClusterTimeMs);
                }
            }
            if (!seekPos(m_fp, elemEnd)) return false;
        } else if (id == kIdBlockGroup && m_curBlockGroupEnd < 0) {
            m_curBlockGroupEnd = elemEnd;
        } else if (id == kIdSimpleBlock || (id == kIdBlock && m_curBlockGroupEnd >= 0)) {
            int64_t blockAvail = elemEnd - bodyStart;
            size_t bsz = (blockAvail > 0)
                ? static_cast<size_t>(std::min<int64_t>(blockAvail, static_cast<int64_t>(kMaxBlockBytes)))
                : 0;
            if (bsz > 0 && static_cast<int64_t>(bsz) == blockAvail) {
                m_blockBuf.resize(bsz);
                if (!readExact(m_fp, m_blockBuf.data(), bsz)) return false;
                decodeBlockData(m_blockBuf.data(), bsz);
                if (!m_pcmQueue.empty()) {
                    return true;
                }
            } else {
                if (!seekPos(m_fp, elemEnd)) return false;
            }
        } else {
            if (elemEnd <= bodyStart) return false;
            if (!seekPos(m_fp, elemEnd)) return false;
        }
    }
    return false;
}

size_t WebmOpusDecoder::readStereoFrames(int16_t* dst, size_t maxFrames) {
    if (!m_fp || !m_dec || !dst || maxFrames == 0) return 0;

    size_t writtenFrames = 0;
    while (writtenFrames < maxFrames) {
        if (m_pcmQueuePos >= m_pcmQueue.size()) {
            if (!readNextPacketIntoQueue()) break;
        }
        size_t availFrames = (m_pcmQueue.size() - m_pcmQueuePos) / 2;
        size_t takeFrames = std::min(maxFrames - writtenFrames, availFrames);
        if (takeFrames == 0) break;

        memcpy(dst + writtenFrames * 2,
               m_pcmQueue.data() + m_pcmQueuePos,
               takeFrames * 2 * sizeof(int16_t));
        m_pcmQueuePos += takeFrames * 2;
        writtenFrames += takeFrames;
    }
    return writtenFrames;
}

bool WebmOpusDecoder::seekFrames(int64_t targetFrame, int64_t* outActualFrame) {
    if (!m_fp || !m_dec || m_firstClusterPos < 0) return false;
    if (targetFrame < 0) targetFrame = 0;
    if (m_totalFrames > 0 && targetFrame > m_totalFrames) targetFrame = m_totalFrames;

    int64_t targetMs = mulDivSat(targetFrame, 1000LL, 48000LL);

    // 1. Find the closest already-indexed cluster <= targetMs
    int64_t scanStart = m_firstClusterPos;
    int64_t bestOffset = m_firstClusterPos;
    int64_t bestTimeMs = 0;

    for (const auto& cp : m_clusterIndex) {
        if (cp.timeMs <= targetMs) {
            bestOffset = cp.fileOffset;
            bestTimeMs = cp.timeMs;
            scanStart = cp.fileOffset;
        } else {
            break;
        }
    }

    // 2. If targetMs lies beyond our indexed clusters, scan forward across Cluster headers
    bool needForwardScan = m_clusterIndex.empty() || (targetMs > m_clusterIndex.back().timeMs);
    if (needForwardScan) {
        if (!seekPos(m_fp, scanStart)) return false;
        while (tellPos(m_fp) < m_segmentEnd) {
            int64_t elemStart = tellPos(m_fp);
            uint32_t id = 0;
            uint64_t sz = 0;
            bool unknown = false;
            if (!readElementId(m_fp, id) || !readVintSize(m_fp, sz, unknown)) break;
            int64_t bodyStart = tellPos(m_fp);
            int64_t elemEnd = clampEnd(bodyStart, sz, unknown, m_segmentEnd);

            if (id == kIdCluster) {
                // Read cluster Timecode (usually the very first child element)
                int64_t clusterMs = bestTimeMs;
                bool gotTc = false;
                while (tellPos(m_fp) < elemEnd) {
                    uint32_t cid = 0;
                    uint64_t csz = 0;
                    bool cunk = false;
                    if (!readElementId(m_fp, cid) || !readVintSize(m_fp, csz, cunk)) break;
                    int64_t cBody = tellPos(m_fp);
                    int64_t cEnd = clampEnd(cBody, csz, cunk, elemEnd);
                    if (cid == kIdTimecode) {
                        uint64_t tc = 0;
                        if (readUintBE(m_fp, csz, tc)) {
                            clusterMs = tcToMs(tc, m_timecodeScaleNs);
                            gotTc = true;
                        }
                        break;
                    }
                    if (cid == kIdSimpleBlock || cid == kIdBlockGroup || cEnd <= cBody) break;
                    if (!seekPos(m_fp, cEnd)) break;
                }
                if (gotTc) {
                    recordClusterPoint(elemStart, clusterMs);
                    if (clusterMs <= targetMs) {
                        bestOffset = elemStart;
                        bestTimeMs = clusterMs;
                    } else {
                        break;
                    }
                }
                if (unknown || elemEnd <= bodyStart) break;
                if (!seekPos(m_fp, elemEnd)) break;
            } else {
                if (elemEnd <= bodyStart) break;
                if (!seekPos(m_fp, elemEnd)) break;
            }
        }
    }

    if (!seekPos(m_fp, bestOffset)) return false;
    if (opus_decoder_ctl(m_dec, OPUS_RESET_STATE) != OPUS_OK) return false;
    m_curClusterStart = -1;
    m_curClusterEnd = -1;
    m_curBlockGroupEnd = -1;
    m_curClusterTimeMs = bestTimeMs;
    m_pcmQueue.clear();
    m_pcmQueuePos = 0;

    if (targetFrame == 0) {
        m_preSkipRemaining = m_preSkipSamples;
        if (outActualFrame) *outActualFrame = 0;
        return true;
    }

    // 3. Advance within the cluster to (targetMs - 80ms) for Opus pre-roll convergence
    int64_t preRollMs = std::max<int64_t>(0, targetMs - 80);
    int64_t actualFrame = mulDivSat(bestTimeMs, 48000LL, 1000LL);
    bool foundBlock = false;

    while (tellPos(m_fp) < m_segmentEnd) {
        int64_t curPos = tellPos(m_fp);
        if (m_curBlockGroupEnd >= 0 && curPos >= m_curBlockGroupEnd) {
            m_curBlockGroupEnd = -1;
        }
        if (m_curClusterEnd >= 0 && curPos >= m_curClusterEnd) {
            m_curClusterEnd = -1;
            m_curClusterStart = -1;
        }

        int64_t elemStart = curPos;
        uint32_t id = 0;
        uint64_t sz = 0;
        bool unknown = false;
        if (!readElementId(m_fp, id) || !readVintSize(m_fp, sz, unknown)) break;
        int64_t bodyStart = tellPos(m_fp);

        if (id == kIdCluster) {
            m_curBlockGroupEnd = -1;
            m_curClusterStart = elemStart;
            m_curClusterEnd = clampEnd(bodyStart, sz, unknown, m_segmentEnd);
            continue;
        }

        int64_t containerLimit = (m_curBlockGroupEnd >= 0) ? m_curBlockGroupEnd
                               : (m_curClusterEnd >= 0)    ? m_curClusterEnd
                                                           : m_segmentEnd;
        int64_t elemEnd = clampEnd(bodyStart, sz, unknown, containerLimit);

        if (m_curClusterEnd < 0) {
            if (elemEnd <= bodyStart) break;
            if (!seekPos(m_fp, elemEnd)) break;
            continue;
        }

        if (id == kIdTimecode && m_curBlockGroupEnd < 0) {
            uint64_t tc = 0;
            if (readUintBE(m_fp, sz, tc)) {
                m_curClusterTimeMs = tcToMs(tc, m_timecodeScaleNs);
                if (m_curClusterStart >= 0) {
                    recordClusterPoint(m_curClusterStart, m_curClusterTimeMs);
                }
            }
            if (!seekPos(m_fp, elemEnd)) break;
        } else if (id == kIdBlockGroup && m_curBlockGroupEnd < 0) {
            m_curBlockGroupEnd = elemEnd;
        } else if (id == kIdSimpleBlock || (id == kIdBlock && m_curBlockGroupEnd >= 0)) {
            int64_t avail = elemEnd - bodyStart;
            if (avail <= 0) break;
            size_t peekLen = static_cast<size_t>(std::min<int64_t>(avail, 12));
            uint8_t hdr[12]{};
            if (peekLen >= 4 && readExact(m_fp, hdr, peekLen)) {
                size_t hpos = 0;
                uint64_t trackNum = 0;
                if (readVintFromMem(hdr, peekLen, hpos, trackNum) &&
                    trackNum == m_audioTrackNumber && hpos + 3 <= peekLen) {
                    int16_t relTc = static_cast<int16_t>(
                        (static_cast<uint16_t>(hdr[hpos]) << 8) |
                        static_cast<uint16_t>(hdr[hpos + 1]));
                    int64_t relMs = mulDivSat(static_cast<int64_t>(relTc),
                                              static_cast<int64_t>(m_timecodeScaleNs), 1000000LL);
                    int64_t blockMs = m_curClusterTimeMs;
                    if (relMs > 0 && blockMs > INT64_MAX - relMs) blockMs = INT64_MAX;
                    else if (relMs < 0 && blockMs < INT64_MIN - relMs) blockMs = INT64_MIN;
                    else blockMs += relMs;
                    if (blockMs >= preRollMs) {
                        if (!seekPos(m_fp, elemStart)) return false;
                        int64_t skipMs = std::max<int64_t>(0, targetMs - blockMs);
                        int extraPreSkip = (blockMs <= 0 && m_curClusterTimeMs == 0) ? m_preSkipSamples : 0;
                        m_preSkipRemaining = static_cast<int>(
                            std::min<int64_t>(mulDivSat(skipMs, 48LL, 1LL) + extraPreSkip, 48000LL));
                        actualFrame = (blockMs > targetMs) ? mulDivSat(blockMs, 48LL, 1LL) : targetFrame;
                        foundBlock = true;
                        break;
                    }
                }
            }
            if (elemEnd <= bodyStart) break;
            if (!seekPos(m_fp, elemEnd)) break;
        } else {
            if (elemEnd <= bodyStart) break;
            if (!seekPos(m_fp, elemEnd)) break;
        }
    }

    if (!foundBlock) {
        m_preSkipRemaining = 0;
        actualFrame = (m_totalFrames > 0) ? m_totalFrames : targetFrame;
    }

    if (outActualFrame) {
        *outActualFrame = actualFrame;
    }
    return true;
}

} // namespace ytm

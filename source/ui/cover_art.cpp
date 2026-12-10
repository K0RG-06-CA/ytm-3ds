#include "ui/cover_art.hpp"

#include <3ds.h>
#include <algorithm>
#include <csetjmp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <jpeglib.h>
#include <mpg123.h>
#include <sys/stat.h>

namespace ytm {

namespace {

constexpr int    kTexSize         = 128;
constexpr size_t kMaxJpegBytes    = 4 * 1024 * 1024; // 4 MB max JPEG input
constexpr unsigned kMaxSrcDim     = 4096;
constexpr unsigned kMaxDecodedDim = 1024;
constexpr long   kMaxJpegMemBytes = 4 * 1024 * 1024; // Cap libjpeg internal allocations

struct JpegErrMgr {
    jpeg_error_mgr pub;
    jmp_buf setjmpBuf;
};

void jpegErrorExit(j_common_ptr cinfo) {
    auto* err = reinterpret_cast<JpegErrMgr*>(cinfo->err);
    longjmp(err->setjmpBuf, 1);
}

inline uint32_t mortonOffset(uint32_t x, uint32_t y) {
    return ((x & 1) << 0) | ((y & 1) << 1) |
           ((x & 2) << 1) | ((y & 2) << 2) |
           ((x & 4) << 2) | ((y & 4) << 3);
}

// Pure-C decoding helper (no C++ objects with non-trivial destructors across longjmp)
bool decodeJpegToRawRgb(jpeg_decompress_struct& cinfo,
                        uint8_t** outRgb,
                        int& outW,
                        int& outH) {
    *outRgb = nullptr;
    if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK) {
        return false;
    }

    // Validate header dimensions BEFORE jpeg_start_decompress() allocates internal buffers
    if (cinfo.image_width == 0 || cinfo.image_height == 0 ||
        cinfo.image_width > kMaxSrcDim || cinfo.image_height > kMaxSrcDim) {
        jpeg_abort_decompress(&cinfo);
        return false;
    }

    cinfo.out_color_space = JCS_RGB;
    if (cinfo.mem) {
        cinfo.mem->max_memory_to_use = kMaxJpegMemBytes;
    }

    unsigned maxDim = std::max(cinfo.image_width, cinfo.image_height);
    if (maxDim >= 1024) {
        cinfo.scale_num = 1;
        cinfo.scale_denom = 8;
    } else if (maxDim >= 512) {
        cinfo.scale_num = 1;
        cinfo.scale_denom = 4;
    } else if (maxDim >= 256) {
        cinfo.scale_num = 1;
        cinfo.scale_denom = 2;
    }

    if (!jpeg_start_decompress(&cinfo)) {
        jpeg_abort_decompress(&cinfo);
        return false;
    }

    if (cinfo.output_width == 0 || cinfo.output_height == 0 ||
        cinfo.output_width > kMaxDecodedDim || cinfo.output_height > kMaxDecodedDim ||
        cinfo.output_components != 3) {
        jpeg_abort_decompress(&cinfo);
        return false;
    }

    outW = static_cast<int>(cinfo.output_width);
    outH = static_cast<int>(cinfo.output_height);
    size_t rowStride = static_cast<size_t>(outW) * 3;
    size_t totalBytes = rowStride * static_cast<size_t>(outH);

    auto* buf = static_cast<uint8_t*>(malloc(totalBytes));
    if (!buf) {
        jpeg_abort_decompress(&cinfo);
        return false;
    }
    *outRgb = buf;

    while (cinfo.output_scanline < cinfo.output_height) {
        JSAMPROW rowPtr = buf + static_cast<size_t>(cinfo.output_scanline) * rowStride;
        if (jpeg_read_scanlines(&cinfo, &rowPtr, 1) != 1) {
            jpeg_abort_decompress(&cinfo);
            return false;
        }
    }

    jpeg_finish_decompress(&cinfo);
    return true;
}

// Raw decode helpers: malloc'd RGB24 out (caller frees). No GPU work.
bool decodeJpegFileRaw(const std::string& path, uint8_t** outRgb, int& outW, int& outH) {
    *outRgb = nullptr;
    struct stat st {};
    if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size < 16 || static_cast<size_t>(st.st_size) > kMaxJpegBytes) {
        return false;
    }

    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) return false;

    jpeg_decompress_struct cinfo{};
    JpegErrMgr jerr{};
    uint8_t* volatile rgbBuf = nullptr;
    int w = 0, h = 0;

    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = jpegErrorExit;

    if (setjmp(jerr.setjmpBuf)) {
        jpeg_destroy_decompress(&cinfo);
        fclose(fp);
        free(rgbBuf);
        return false;
    }

    jpeg_create_decompress(&cinfo);
    jpeg_stdio_src(&cinfo, fp);

    uint8_t* raw = nullptr;
    bool ok = decodeJpegToRawRgb(cinfo, &raw, w, h);
    rgbBuf = raw;

    jpeg_destroy_decompress(&cinfo);
    fclose(fp);

    if (!ok || !rgbBuf) {
        free(rgbBuf);
        return false;
    }
    *outRgb = rgbBuf;
    outW = w;
    outH = h;
    return true;
}

bool decodeJpegMemoryRaw(const uint8_t* data, size_t size, uint8_t** outRgb, int& outW, int& outH) {
    *outRgb = nullptr;
    if (!data || size < 16 || size > kMaxJpegBytes) return false;

    jpeg_decompress_struct cinfo{};
    JpegErrMgr jerr{};
    uint8_t* volatile rgbBuf = nullptr;
    int w = 0, h = 0;

    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = jpegErrorExit;

    if (setjmp(jerr.setjmpBuf)) {
        jpeg_destroy_decompress(&cinfo);
        free(rgbBuf);
        return false;
    }

    jpeg_create_decompress(&cinfo);
    jpeg_mem_src(&cinfo, data, static_cast<unsigned long>(size));

    uint8_t* raw = nullptr;
    bool ok = decodeJpegToRawRgb(cinfo, &raw, w, h);
    rgbBuf = raw;

    jpeg_destroy_decompress(&cinfo);

    if (!ok || !rgbBuf) {
        free(rgbBuf);
        return false;
    }
    *outRgb = rgbBuf;
    outW = w;
    outH = h;
    return true;
}

} // namespace

CoverArt::~CoverArt() {
    clear();
}

void CoverArt::clear() {
    if (m_loaded) {
        C3D_TexDelete(&m_tex);
        m_loaded = false;
    }
    memset(&m_image, 0, sizeof(m_image));
}

bool CoverArt::uploadRgb24(const uint8_t* rgb, int srcW, int srcH) {
    if (!rgb || srcW <= 0 || srcH <= 0) return false;

    clear();

    if (!C3D_TexInit(&m_tex, kTexSize, kTexSize, GPU_RGBA8)) {
        return false;
    }
    C3D_TexSetFilter(&m_tex, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap(&m_tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);

    auto* dst = static_cast<uint32_t*>(m_tex.data);

    int cropSize = std::min(srcW, srcH);
    int cropX = (srcW - cropSize) / 2;
    int cropY = (srcH - cropSize) / 2;

    for (int y = 0; y < kTexSize; ++y) {
        int ty = kTexSize - 1 - y;
        float fy = (static_cast<float>(y) + 0.5f) * static_cast<float>(cropSize) / static_cast<float>(kTexSize);
        int sy = std::min(srcH - 1, std::max(0, cropY + static_cast<int>(fy)));

        for (int x = 0; x < kTexSize; ++x) {
            float fx = (static_cast<float>(x) + 0.5f) * static_cast<float>(cropSize) / static_cast<float>(kTexSize);
            int sx = std::min(srcW - 1, std::max(0, cropX + static_cast<int>(fx)));

            const uint8_t* p = rgb + (static_cast<size_t>(sy) * static_cast<size_t>(srcW) + static_cast<size_t>(sx)) * 3;
            uint32_t abgr = (static_cast<uint32_t>(p[0]) << 24) |
                            (static_cast<uint32_t>(p[1]) << 16) |
                            (static_cast<uint32_t>(p[2]) << 8)  | 0xFFu;

            uint32_t tileIdx = (static_cast<uint32_t>(ty) >> 3) * (kTexSize >> 3) +
                               (static_cast<uint32_t>(x) >> 3);
            uint32_t dstIdx = tileIdx * 64 + mortonOffset(static_cast<uint32_t>(x), static_cast<uint32_t>(ty));
            dst[dstIdx] = abgr;
        }
    }

    GSPGPU_FlushDataCache(m_tex.data, m_tex.size);

    m_subtex.width  = kTexSize;
    m_subtex.height = kTexSize;
    m_subtex.left   = 0.0f;
    m_subtex.top    = 1.0f;
    m_subtex.right  = 1.0f;
    m_subtex.bottom = 0.0f;

    m_image.tex    = &m_tex;
    m_image.subtex = &m_subtex;
    m_loaded       = true;
    return true;
}

bool CoverArt::loadFromJpegFile(const std::string& path) {
    uint8_t* rgbBuf = nullptr;
    int w = 0, h = 0;
    if (!decodeJpegFileRaw(path, &rgbBuf, w, h)) return false;
    bool uploaded = uploadRgb24(rgbBuf, w, h);
    free(rgbBuf);
    return uploaded;
}

bool CoverArt::loadFromJpegMemory(const uint8_t* data, size_t size) {
    uint8_t* rgbBuf = nullptr;
    int w = 0, h = 0;
    if (!decodeJpegMemoryRaw(data, size, &rgbBuf, w, h)) return false;
    bool uploaded = uploadRgb24(rgbBuf, w, h);
    free(rgbBuf);
    return uploaded;
}

bool CoverArt::uploadDecoded(const uint8_t* rgb, int w, int h) {
    return uploadRgb24(rgb, w, h);
}

bool CoverArt::decodeJpegFileToRgb(const std::string& path, std::vector<uint8_t>& outRgb,
                                   int& outW, int& outH) {
    outRgb.clear();
    uint8_t* rgbBuf = nullptr;
    int w = 0, h = 0;
    if (!decodeJpegFileRaw(path, &rgbBuf, w, h)) return false;
    outRgb.assign(rgbBuf, rgbBuf + static_cast<size_t>(w) * static_cast<size_t>(h) * 3);
    free(rgbBuf);
    outW = w;
    outH = h;
    return true;
}

bool CoverArt::decodeMp3CoverToRgb(const std::string& path, std::vector<uint8_t>& outRgb,
                                   int& outW, int& outH) {
    outRgb.clear();
    mpg123_handle* mh = mpg123_new(nullptr, nullptr);
    if (!mh) return false;

    mpg123_param(mh, MPG123_ADD_FLAGS, MPG123_PICTURE, 0.0);
    bool decoded = false;

    if (mpg123_open(mh, path.c_str()) == MPG123_OK) {
        mpg123_id3v1* v1 = nullptr;
        mpg123_id3v2* v2 = nullptr;
        if (mpg123_id3(mh, &v1, &v2) == MPG123_OK && v2 && v2->picture && v2->pictures > 0) {
            for (size_t i = 0; i < v2->pictures && !decoded; ++i) {
                const auto& pic = v2->picture[i];
                if (pic.data && pic.size > 32 && pic.size <= kMaxJpegBytes) {
                    if (pic.data[0] == 0xFF && pic.data[1] == 0xD8 && pic.data[2] == 0xFF) {
                        uint8_t* rgbBuf = nullptr;
                        int w = 0, h = 0;
                        if (decodeJpegMemoryRaw(pic.data, pic.size, &rgbBuf, w, h)) {
                            outRgb.assign(rgbBuf, rgbBuf + static_cast<size_t>(w) * static_cast<size_t>(h) * 3);
                            free(rgbBuf);
                            outW = w;
                            outH = h;
                            decoded = true;
                        }
                    }
                }
            }
        }
        mpg123_close(mh);
    }

    mpg123_delete(mh);
    return decoded;
}

bool CoverArt::loadFromMp3File(const std::string& mp3Path) {
    mpg123_handle* mh = mpg123_new(nullptr, nullptr);
    if (!mh) return false;

    mpg123_param(mh, MPG123_ADD_FLAGS, MPG123_PICTURE, 0.0);
    bool loaded = false;

    if (mpg123_open(mh, mp3Path.c_str()) == MPG123_OK) {
        // Parse leading ID3v2 tags without full-file scan
        mpg123_id3v1* v1 = nullptr;
        mpg123_id3v2* v2 = nullptr;
        if (mpg123_id3(mh, &v1, &v2) == MPG123_OK && v2 && v2->picture && v2->pictures > 0) {
            for (size_t i = 0; i < v2->pictures; ++i) {
                const auto& pic = v2->picture[i];
                if (pic.data && pic.size > 32 && pic.size <= kMaxJpegBytes) {
                    if (pic.data[0] == 0xFF && pic.data[1] == 0xD8 && pic.data[2] == 0xFF) {
                        if (loadFromJpegMemory(pic.data, pic.size)) {
                            loaded = true;
                            break;
                        }
                    }
                }
            }
        }
        mpg123_close(mh);
    }

    mpg123_delete(mh);
    return loaded;
}

} // namespace ytm

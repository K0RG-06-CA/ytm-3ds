#include "ui/cover_art.hpp"

#include <3ds.h>
#include <algorithm>
#include <csetjmp>
#include <cstdio>
#include <cstring>
#include <jpeglib.h>
#include <mpg123.h>
#include <vector>

namespace ytm {

namespace {

constexpr int kTexSize = 128;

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

bool decodeJpegCommon(jpeg_decompress_struct& cinfo,
                      std::vector<uint8_t>& outRgb,
                      int& outW,
                      int& outH) {
    if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK) {
        return false;
    }
    cinfo.out_color_space = JCS_RGB;
    // Use libjpeg DCT downscaling when source is large (saves RAM & CPU on 3DS)
    if (cinfo.image_width >= 512 && cinfo.image_height >= 512) {
        cinfo.scale_num = 1;
        cinfo.scale_denom = 4;
    } else if (cinfo.image_width >= 256 && cinfo.image_height >= 256) {
        cinfo.scale_num = 1;
        cinfo.scale_denom = 2;
    }

    jpeg_start_decompress(&cinfo);
    outW = static_cast<int>(cinfo.output_width);
    outH = static_cast<int>(cinfo.output_height);
    if (outW <= 0 || outH <= 0 || outW > 1024 || outH > 1024) {
        jpeg_finish_decompress(&cinfo);
        return false;
    }

    size_t rowStride = static_cast<size_t>(outW) * 3;
    outRgb.resize(rowStride * static_cast<size_t>(outH));

    while (cinfo.output_scanline < cinfo.output_height) {
        JSAMPROW rowPtr = outRgb.data() + static_cast<size_t>(cinfo.output_scanline) * rowStride;
        jpeg_read_scanlines(&cinfo, &rowPtr, 1);
    }

    jpeg_finish_decompress(&cinfo);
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

    // Center-crop to square so non-square thumbnails (e.g. 16:9 YouTube video thumbs) look clean
    int cropSize = std::min(srcW, srcH);
    int cropX = (srcW - cropSize) / 2;
    int cropY = (srcH - cropSize) / 2;

    for (int y = 0; y < kTexSize; ++y) {
        // Flip V for PICA200 texture coordinates
        int ty = kTexSize - 1 - y;
        float fy = (static_cast<float>(y) + 0.5f) * static_cast<float>(cropSize) / static_cast<float>(kTexSize);
        int sy = std::min(srcH - 1, std::max(0, cropY + static_cast<int>(fy)));

        for (int x = 0; x < kTexSize; ++x) {
            float fx = (static_cast<float>(x) + 0.5f) * static_cast<float>(cropSize) / static_cast<float>(kTexSize);
            int sx = std::min(srcW - 1, std::max(0, cropX + static_cast<int>(fx)));

            const uint8_t* p = rgb + (static_cast<size_t>(sy) * static_cast<size_t>(srcW) + static_cast<size_t>(sx)) * 3;
            uint32_t r = p[0];
            uint32_t g = p[1];
            uint32_t b = p[2];

            // PICA200 GPU_RGBA8 stores R in MSB, A in LSB (ABGR little-endian u32)
            uint32_t abgr = (r << 24) | (g << 16) | (b << 8) | 0xFFu;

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
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) return false;

    jpeg_decompress_struct cinfo{};
    JpegErrMgr jerr{};
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = jpegErrorExit;

    if (setjmp(jerr.setjmpBuf)) {
        jpeg_destroy_decompress(&cinfo);
        fclose(fp);
        return false;
    }

    jpeg_create_decompress(&cinfo);
    jpeg_stdio_src(&cinfo, fp);

    std::vector<uint8_t> rgb;
    int w = 0, h = 0;
    bool ok = decodeJpegCommon(cinfo, rgb, w, h);

    jpeg_destroy_decompress(&cinfo);
    fclose(fp);

    return ok && uploadRgb24(rgb.data(), w, h);
}

bool CoverArt::loadFromJpegMemory(const uint8_t* data, size_t size) {
    if (!data || size < 16) return false;

    jpeg_decompress_struct cinfo{};
    JpegErrMgr jerr{};
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = jpegErrorExit;

    if (setjmp(jerr.setjmpBuf)) {
        jpeg_destroy_decompress(&cinfo);
        return false;
    }

    jpeg_create_decompress(&cinfo);
    jpeg_mem_src(&cinfo, data, static_cast<unsigned long>(size));

    std::vector<uint8_t> rgb;
    int w = 0, h = 0;
    bool ok = decodeJpegCommon(cinfo, rgb, w, h);

    jpeg_destroy_decompress(&cinfo);
    return ok && uploadRgb24(rgb.data(), w, h);
}

bool CoverArt::loadFromMp3File(const std::string& mp3Path) {
    mpg123_handle* mh = mpg123_new(nullptr, nullptr);
    if (!mh) return false;

    mpg123_param(mh, MPG123_ADD_FLAGS, MPG123_PICTURE, 0.0);
    bool loaded = false;

    if (mpg123_open(mh, mp3Path.c_str()) == MPG123_OK) {
        mpg123_scan(mh);
        mpg123_id3v1* v1 = nullptr;
        mpg123_id3v2* v2 = nullptr;
        if (mpg123_id3(mh, &v1, &v2) == MPG123_OK && v2 && v2->pictures > 0) {
            for (size_t i = 0; i < v2->pictures; ++i) {
                const auto& pic = v2->picture[i];
                if (pic.data && pic.size > 32) {
                    // Check JPEG magic bytes (FF D8 FF)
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

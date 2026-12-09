#pragma once

#include <citro2d.h>
#include <cstddef>
#include <cstdint>
#include <string>

namespace ytm {

// Decodes JPEG album art (from SD file or MP3 ID3v2 APIC memory) into a hardware-swizzled
// 128x128 PICA200 C3D_Tex ready to render with citro2d.
class CoverArt {
public:
    CoverArt() = default;
    ~CoverArt();

    CoverArt(const CoverArt&) = delete;
    CoverArt& operator=(const CoverArt&) = delete;

    bool loadFromJpegFile(const std::string& path);
    bool loadFromJpegMemory(const uint8_t* data, size_t size);
    bool loadFromMp3File(const std::string& mp3Path);
    void clear();

    bool isLoaded() const { return m_loaded; }
    C2D_Image image() const { return m_image; }

private:
    bool uploadRgb24(const uint8_t* rgb, int srcW, int srcH);

    C3D_Tex m_tex{};
    Tex3DS_SubTexture m_subtex{};
    C2D_Image m_image{};
    bool m_loaded = false;
};

} // namespace ytm

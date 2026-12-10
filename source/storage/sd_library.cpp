#include "storage/sd_library.hpp"
#include "audio/webm_opus.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <jansson.h>
#include <mpg123.h>
#include <opusfile.h>
#include <sstream>
#include <sys/stat.h>

namespace ytm {

namespace {

constexpr size_t kMaxLrcFileBytes      = 256 * 1024; // 256 KB
constexpr size_t kMaxSettingsFileBytes = 16 * 1024;  // 16 KB
constexpr size_t kMaxLrcLines          = 2000;
constexpr size_t kMaxLrcLineBytes      = 512;
constexpr size_t kMaxTagsPerLine       = 16;

void mkdirIfNeeded(const char* path) {
    struct stat st {};
    if (stat(path, &st) != 0) {
        mkdir(path, 0777);
    }
}

std::string toLower(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string stripExtension(const std::string& filename) {
    size_t dot = filename.rfind('.');
    size_t slash = filename.rfind('/');
    if (dot == std::string::npos || (slash != std::string::npos && dot <= slash)) {
        return filename;
    }
    return filename.substr(0, dot);
}

bool isConfinedSdPath(const std::string& path) {
    if (path.empty() || path.find("..") != std::string::npos || path.find('\\') != std::string::npos) {
        return false;
    }
    auto startsWithDir = [&](const char* dir) {
        std::string prefix = std::string(dir) + "/";
        return path.rfind(prefix, 0) == 0;
    };
    return startsWithDir(SdLibrary::kMusicDir) ||
           startsWithDir(SdLibrary::kAltMusicDir) ||
           startsWithDir(SdLibrary::kCacheDir);
}

std::string trim(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return s.substr(start, end - start);
}

void probeMp3Metadata(const std::string& path, Track& track) {
    mpg123_handle* mh = mpg123_new(nullptr, nullptr);
    if (!mh) return;
    if (mpg123_open(mh, path.c_str()) == MPG123_OK) {
        long rate = 0;
        int channels = 0, enc = 0;
        if (mpg123_getformat(mh, &rate, &channels, &enc) == MPG123_OK && rate > 0) {
            off_t len = mpg123_length(mh);
            if (len > 0) {
                track.durationSec = static_cast<double>(len) / static_cast<double>(rate);
            }
        }
        mpg123_id3v1* v1 = nullptr;
        mpg123_id3v2* v2 = nullptr;
        if (mpg123_id3(mh, &v1, &v2) == MPG123_OK) {
            if (v2) {
                if (v2->title && v2->title->p && v2->title->p[0]) track.title = trim(v2->title->p);
                if (v2->artist && v2->artist->p && v2->artist->p[0]) track.artist = trim(v2->artist->p);
                if (v2->album && v2->album->p && v2->album->p[0]) track.album = trim(v2->album->p);
            } else if (v1) {
                std::string t(v1->title, strnlen(v1->title, 30));
                std::string a(v1->artist, strnlen(v1->artist, 30));
                std::string al(v1->album, strnlen(v1->album, 30));
                if (!trim(t).empty()) track.title = trim(t);
                if (!trim(a).empty()) track.artist = trim(a);
                if (!trim(al).empty()) track.album = trim(al);
            }
        }
        mpg123_close(mh);
    }
    mpg123_delete(mh);
}

void probeOpusMetadata(const std::string& path, Track& track) {
    if (WebmOpusDecoder::isWebmFile(path)) {
        double dur = 0.0;
        if (WebmOpusDecoder::probeDurationSec(path, dur)) {
            track.durationSec = dur;
        }
        return;
    }
    int err = 0;
    OggOpusFile* of = op_open_file(path.c_str(), &err);
    if (!of) return;
    ogg_int64_t total = op_pcm_total(of, -1);
    if (total > 0) {
        track.durationSec = static_cast<double>(total) / 48000.0;
    }
    const OpusTags* tags = op_tags(of, -1);
    if (tags) {
        const char* t = opus_tags_query(tags, "TITLE", 0);
        const char* a = opus_tags_query(tags, "ARTIST", 0);
        const char* al = opus_tags_query(tags, "ALBUM", 0);
        if (t && t[0]) track.title = trim(t);
        if (a && a[0]) track.artist = trim(a);
        if (al && al[0]) track.album = trim(al);
    }
    op_free(of);
}

void probeWavMetadata(const std::string& path, Track& track) {
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) return;
    uint8_t hdr[44]{};
    if (fread(hdr, 1, 12, fp) == 12 && memcmp(hdr, "RIFF", 4) == 0 && memcmp(hdr + 8, "WAVE", 4) == 0) {
        uint32_t byteRate = 0;
        for (int chunks = 0; chunks < 16; ++chunks) {
            uint8_t ch[8]{};
            if (fread(ch, 1, 8, fp) != 8) break;
            uint32_t csz = static_cast<uint32_t>(ch[4]) |
                           (static_cast<uint32_t>(ch[5]) << 8) |
                           (static_cast<uint32_t>(ch[6]) << 16) |
                           (static_cast<uint32_t>(ch[7]) << 24);
            if (memcmp(ch, "fmt ", 4) == 0 && csz >= 16) {
                uint8_t fmt[16]{};
                if (fread(fmt, 1, 16, fp) == 16) {
                    byteRate = static_cast<uint32_t>(fmt[8]) |
                               (static_cast<uint32_t>(fmt[9]) << 8) |
                               (static_cast<uint32_t>(fmt[10]) << 16) |
                               (static_cast<uint32_t>(fmt[11]) << 24);
                }
                if (csz > 16) fseek(fp, static_cast<long>((csz - 16) + (csz & 1u)), SEEK_CUR);
            } else if (memcmp(ch, "data", 4) == 0) {
                if (byteRate > 0 && csz > 0) {
                    track.durationSec = static_cast<double>(csz) / static_cast<double>(byteRate);
                }
                break;
            } else {
                if (csz >= 0x7FFFFFFFu || fseek(fp, static_cast<long>(csz + (csz & 1u)), SEEK_CUR) != 0) break;
            }
        }
    }
    fclose(fp);
}

void scanDirectory(const std::string& dirPath, std::vector<Track>& out,
                   std::atomic<bool>* cancelFlag) {
    DIR* dir = opendir(dirPath.c_str());
    if (!dir) return;

    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        if (cancelFlag && cancelFlag->load()) break;
        if (ent->d_name[0] == '.') continue;
        std::string name = ent->d_name;
        AudioFormat fmt = SdLibrary::detectFormat(name);
        if (fmt == AudioFormat::Unknown) continue;

        std::string fullPath = dirPath + "/" + name;
        struct stat st {};
        if (stat(fullPath.c_str(), &st) != 0 || S_ISDIR(st.st_mode)) continue;

        Track tr;
        tr.id = stripExtension(name);
        tr.localPath = fullPath;
        tr.source = TrackSource::LocalSD;
        tr.format = fmt;
        tr.cached = true;

        // Fallback parse: "Artist - Title"
        size_t dash = tr.id.find(" - ");
        if (dash != std::string::npos) {
            tr.artist = trim(tr.id.substr(0, dash));
            tr.title = trim(tr.id.substr(dash + 3));
        } else {
            tr.title = tr.id;
            tr.artist = "SD Card";
        }
        tr.album = "Local Library";

        if (fmt == AudioFormat::Mp3) {
            probeMp3Metadata(fullPath, tr);
        } else if (fmt == AudioFormat::Opus) {
            probeOpusMetadata(fullPath, tr);
        } else if (fmt == AudioFormat::Wav) {
            probeWavMetadata(fullPath, tr);
        }

        out.push_back(std::move(tr));
    }
    closedir(dir);
}

} // namespace

void SdLibrary::ensureDirectories() {
    mkdirIfNeeded("sdmc:/3ds");
    mkdirIfNeeded(kBaseDir);
    mkdirIfNeeded(kMusicDir);
    mkdirIfNeeded(kCacheDir);
}

AudioFormat SdLibrary::detectFormat(const std::string& path) {
    size_t dot = path.rfind('.');
    if (dot == std::string::npos) return AudioFormat::Unknown;
    std::string ext = toLower(path.substr(dot));
    if (ext == ".mp3") return AudioFormat::Mp3;
    if (ext == ".opus" || ext == ".ogg" || ext == ".webm") return AudioFormat::Opus;
    if (ext == ".wav") return AudioFormat::Wav;
    return AudioFormat::Unknown;
}

std::string SdLibrary::sanitizeFilename(const std::string& name) {
    std::string out;
    out.reserve(std::min<size_t>(name.size(), 80));
    for (char c : name) {
        // Disallow '.' and path separators to strictly prevent path traversal ("..")
        if (std::isalnum(static_cast<unsigned char>(c)) || c == ' ' || c == '-' || c == '_') {
            out.push_back(c);
        } else {
            out.push_back('_');
        }
        if (out.size() >= 80) break;
    }
    out = trim(out);
    if (out.empty()) out = "track";
    return out;
}

std::vector<Track> SdLibrary::scanLocalTracks(std::atomic<bool>* cancelFlag) {
    ensureDirectories();
    std::vector<Track> tracks;
    scanDirectory(kMusicDir, tracks, cancelFlag);
    if (!cancelFlag || !cancelFlag->load()) {
        scanDirectory(kAltMusicDir, tracks, cancelFlag);
    }

    std::sort(tracks.begin(), tracks.end(), [](const Track& a, const Track& b) {
        return toLower(a.title) < toLower(b.title);
    });
    return tracks;
}

std::vector<LyricLine> SdLibrary::parseLrcText(const std::string& lrcText) {
    std::vector<LyricLine> lines;
    if (lrcText.empty() || lrcText.size() > kMaxLrcFileBytes) return lines;

    std::istringstream iss(lrcText);
    std::string raw;
    while (std::getline(iss, raw)) {
        if (lines.size() >= kMaxLrcLines) break;
        if (!raw.empty() && raw.back() == '\r') raw.pop_back();
        if (raw.empty()) continue;
        if (raw.size() > kMaxLrcLineBytes) raw.resize(kMaxLrcLineBytes);

        // Parse one or more [mm:ss.xx] timestamps at start of line
        std::vector<double> times;
        size_t pos = 0;
        while (pos < raw.size() && raw[pos] == '[' && times.size() < kMaxTagsPerLine) {
            size_t close = raw.find(']', pos);
            if (close == std::string::npos) break;
            std::string tag = raw.substr(pos + 1, close - pos - 1);
            size_t colon = tag.find(':');
            if (colon != std::string::npos) {
                std::string minStr = tag.substr(0, colon);
                std::string secStr = tag.substr(colon + 1);
                if (!minStr.empty() && !secStr.empty()) {
                    char* endMin = nullptr;
                    char* endSec = nullptr;
                    errno = 0;
                    long mins = std::strtol(minStr.c_str(), &endMin, 10);
                    bool minOk = (errno == 0 && endMin && *endMin == '\0' && mins >= 0 && mins <= 9999);
                    errno = 0;
                    double secs = std::strtod(secStr.c_str(), &endSec);
                    bool secOk = (errno == 0 && endSec && *endSec == '\0' &&
                                  std::isfinite(secs) && secs >= 0.0 && secs < 60000.0);
                    if (minOk && secOk) {
                        double total = static_cast<double>(mins) * 60.0 + secs;
                        if (std::isfinite(total)) {
                            times.push_back(total);
                        }
                    }
                }
            }
            pos = close + 1;
        }
        std::string text = trim(raw.substr(pos));
        if (!times.empty() && !text.empty()) {
            for (double t : times) {
                if (lines.size() >= kMaxLrcLines) break;
                lines.push_back({t, text});
            }
        }
    }
    std::sort(lines.begin(), lines.end(), [](const LyricLine& a, const LyricLine& b) {
        return a.timeSec < b.timeSec;
    });
    return lines;
}

std::vector<LyricLine> SdLibrary::loadLyricsForTrack(const Track& track) {
    std::vector<std::string> candidates;
    if (!track.localPath.empty() && isConfinedSdPath(track.localPath)) {
        candidates.push_back(stripExtension(track.localPath) + ".lrc");
    }
    if (!track.id.empty()) {
        candidates.push_back(std::string(kCacheDir) + "/" + sanitizeFilename(track.id) + ".lrc");
    }
    for (const auto& p : candidates) {
        if (!isConfinedSdPath(p)) continue;
        struct stat st {};
        if (stat(p.c_str(), &st) != 0 || !S_ISREG(st.st_mode) ||
            st.st_size <= 0 || static_cast<size_t>(st.st_size) > kMaxLrcFileBytes) {
            continue;
        }
        std::ifstream ifs(p, std::ios::binary);
        if (!ifs.good()) continue;
        std::string buf(static_cast<size_t>(st.st_size), '\0');
        ifs.read(&buf[0], static_cast<std::streamsize>(buf.size()));
        auto got = ifs.gcount();
        if (got > 0) {
            buf.resize(static_cast<size_t>(got));
            auto parsed = parseLrcText(buf);
            if (!parsed.empty()) return parsed;
        }
    }
    return {};
}

bool SdLibrary::saveLyricsForTrack(const Track& track, const std::string& lrcText) {
    if (lrcText.empty() || lrcText.size() > kMaxLrcFileBytes) return false;
    ensureDirectories();
    std::string dest = (!track.localPath.empty() && isConfinedSdPath(track.localPath))
        ? (stripExtension(track.localPath) + ".lrc")
        : (std::string(kCacheDir) + "/" + sanitizeFilename(track.id) + ".lrc");
    if (!isConfinedSdPath(dest)) return false;

    std::ofstream ofs(dest, std::ios::binary | std::ios::trunc);
    if (!ofs.good()) return false;
    ofs.write(lrcText.data(), static_cast<std::streamsize>(lrcText.size()));
    ofs.flush();
    return ofs.good();
}

void SdLibrary::loadSettings(AppSettings& settings) {
    struct stat st {};
    if (stat(kSettingsPath, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size <= 0 || static_cast<size_t>(st.st_size) > kMaxSettingsFileBytes) {
        return;
    }

    json_error_t err {};
    json_t* root = json_load_file(kSettingsPath, 0, &err);
    if (!root || !json_is_object(root)) {
        if (root) json_decref(root);
        return;
    }
    json_t* v = nullptr;
    if ((v = json_object_get(root, "pocketModeEnabled")) && json_is_boolean(v))
        settings.pocketModeEnabled = json_boolean_value(v);
    if ((v = json_object_get(root, "pocketShoulderSkip")) && json_is_boolean(v))
        settings.pocketShoulderSkip = json_boolean_value(v);
    if ((v = json_object_get(root, "offlineOnly")) && json_is_boolean(v))
        settings.offlineOnly = json_boolean_value(v);
    if ((v = json_object_get(root, "shuffle")) && json_is_boolean(v))
        settings.shuffle = json_boolean_value(v);
    if ((v = json_object_get(root, "repeat")) && json_is_integer(v)) {
        json_int_t raw = json_integer_value(v);
        int norm = static_cast<int>(((raw % 3) + 3) % 3);
        settings.repeat = static_cast<RepeatMode>(norm);
    }
    if ((v = json_object_get(root, "accentIndex")) && json_is_integer(v)) {
        json_int_t raw = json_integer_value(v);
        settings.accentIndex = static_cast<int>(((raw % 6) + 6) % 6);
    }
    if ((v = json_object_get(root, "uiTheme")) && json_is_integer(v)) {
        json_int_t raw = json_integer_value(v);
        settings.uiTheme = static_cast<UiTheme>(((raw % 2) + 2) % 2);
    }
    if ((v = json_object_get(root, "wallpaper")) && json_is_integer(v)) {
        json_int_t raw = json_integer_value(v);
        int cnt = static_cast<int>(AeroWallpaper::Count);
        settings.wallpaper = static_cast<AeroWallpaper>(((raw % cnt) + cnt) % cnt);
    }
    if ((v = json_object_get(root, "authUser")) && json_is_integer(v)) {
        json_int_t raw = json_integer_value(v);
        settings.authUser = static_cast<int>(((raw % 4) + 4) % 4);
    }
    if ((v = json_object_get(root, "proxyUrl")) && json_is_string(v)) {
        std::string s = json_string_value(v);
        if (s.size() <= 256) settings.proxyUrl = std::move(s);
    }
    if ((v = json_object_get(root, "proxyToken")) && json_is_string(v)) {
        std::string s = json_string_value(v);
        if (s.size() <= 256) settings.proxyToken = std::move(s);
    }

    json_decref(root);
}

void SdLibrary::saveSettings(const AppSettings& settings) {
    ensureDirectories();
    json_t* root = json_object();
    if (!root) return;

    json_object_set_new(root, "pocketModeEnabled", json_boolean(settings.pocketModeEnabled));
    json_object_set_new(root, "pocketShoulderSkip", json_boolean(settings.pocketShoulderSkip));
    json_object_set_new(root, "offlineOnly", json_boolean(settings.offlineOnly));
    json_object_set_new(root, "shuffle", json_boolean(settings.shuffle));
    json_object_set_new(root, "repeat", json_integer(static_cast<int>(settings.repeat)));
    json_object_set_new(root, "accentIndex", json_integer(settings.accentIndex));
    json_object_set_new(root, "uiTheme", json_integer(static_cast<int>(settings.uiTheme)));
    json_object_set_new(root, "wallpaper", json_integer(static_cast<int>(settings.wallpaper)));
    json_object_set_new(root, "authUser", json_integer(settings.authUser));
    json_object_set_new(root, "proxyUrl", json_string(settings.proxyUrl.c_str()));
    json_object_set_new(root, "proxyToken", json_string(settings.proxyToken.c_str()));

    std::string tmpPath = std::string(kSettingsPath) + ".tmp";
    if (json_dump_file(root, tmpPath.c_str(), JSON_INDENT(2)) == 0) {
        remove(kSettingsPath);
        rename(tmpPath.c_str(), kSettingsPath);
    } else {
        remove(tmpPath.c_str());
    }
    json_decref(root);
}

uint64_t SdLibrary::getCacheSizeBytes(std::atomic<bool>* cancelFlag) {
    uint64_t total = 0;
    DIR* dir = opendir(kCacheDir);
    if (!dir) return 0;
    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        if (cancelFlag && cancelFlag->load()) break;
        if (ent->d_name[0] == '.') continue;
        std::string full = std::string(kCacheDir) + "/" + ent->d_name;
        struct stat st {};
        if (stat(full.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
            total += static_cast<uint64_t>(st.st_size);
        }
    }
    closedir(dir);
    return total;
}

int SdLibrary::clearCache(std::atomic<bool>* cancelFlag) {
    int removed = 0;
    DIR* dir = opendir(kCacheDir);
    if (!dir) return 0;
    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        if (cancelFlag && cancelFlag->load()) break;
        if (ent->d_name[0] == '.') continue;
        std::string full = std::string(kCacheDir) + "/" + ent->d_name;
        if (remove(full.c_str()) == 0) {
            ++removed;
        }
    }
    closedir(dir);
    return removed;
}

} // namespace ytm

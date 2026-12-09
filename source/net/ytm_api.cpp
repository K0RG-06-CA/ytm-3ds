#include "net/ytm_api.hpp"
#include "net/auth.hpp"
#include "net/http.hpp"
#include "storage/sd_library.hpp"

#include <3ds.h>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <jansson.h>
#include <mbedtls/platform_util.h>
#include <sys/stat.h>

namespace ytm {

namespace {

constexpr const char* kSearchUrl = "https://music.youtube.com/youtubei/v1/search?prettyPrint=false";
constexpr const char* kBrowseUrl = "https://music.youtube.com/youtubei/v1/browse?prettyPrint=false";
constexpr const char* kPlayerUrl = "https://www.youtube.com/youtubei/v1/player?prettyPrint=false";

constexpr int    kMaxJsonDepth    = 32;
constexpr size_t kMaxJsonNodes    = 80000;
constexpr size_t kMaxLyricsBytes  = 64 * 1024;

LightLock g_proxyLock{};
bool g_proxyLockInit = false;
std::string g_proxyUrl;
std::string g_proxyToken;

void ensureProxyLock() {
    if (!g_proxyLockInit) {
        LightLock_Init(&g_proxyLock);
        g_proxyLockInit = true;
    }
}

bool detectAudioMagic(const std::string& path, AudioFormat& outFmt);

bool jsonNestingOk(const std::string& body) {
    int depth = 0;
    bool inStr = false;
    bool esc = false;
    for (char c : body) {
        if (inStr) {
            if (esc) esc = false;
            else if (c == '\\') esc = true;
            else if (c == '"') inStr = false;
        } else if (c == '"') {
            inStr = true;
        } else if (c == '{' || c == '[') {
            if (++depth > kMaxJsonDepth) return false;
        } else if (c == '}' || c == ']') {
            if (depth > 0) --depth;
        }
    }
    return true;
}

bool isValidVideoId(const std::string& id) {
    if (id.empty() || id.size() > 16) return false;
    for (unsigned char c : id) {
        if (!std::isalnum(c) && c != '_' && c != '-') return false;
    }
    return true;
}

// Q7: Strictly extract authority host and reject '@', '\\', '%' userinfo/parser-differential tricks
std::string extractAuthorityHost(const std::string& url, size_t schemeLen) {
    size_t authEnd = url.find_first_of("/?#", schemeLen);
    std::string authority = (authEnd == std::string::npos)
        ? url.substr(schemeLen)
        : url.substr(schemeLen, authEnd - schemeLen);
    if (authority.empty()) return {};
    for (char c : authority) {
        if (c == '@' || c == '\\' || c == '%' || c == '[' || c == ']' ||
            static_cast<unsigned char>(c) <= 0x20) {
            return {};
        }
    }
    size_t colon = authority.find(':');
    if (colon != std::string::npos) {
        std::string portStr = authority.substr(colon + 1);
        if (portStr.empty() || portStr.size() > 5) return {};
        unsigned port = 0;
        for (char c : portStr) {
            if (c < '0' || c > '9') return {};
            port = port * 10u + static_cast<unsigned>(c - '0');
        }
        if (port == 0 || port > 65535u) return {};
    }
    std::string host = (colon == std::string::npos) ? authority : authority.substr(0, colon);
    for (char& c : host) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    }
    return host;
}

std::string extractHttpsHost(const std::string& url) {
    if (url.rfind("https://", 0) != 0) return {};
    return extractAuthorityHost(url, 8);
}

bool parseIpv4Strict(const std::string& host, unsigned octets[4]) {
    size_t pos = 0;
    for (int part = 0; part < 4; ++part) {
        size_t dot = (part < 3) ? host.find('.', pos) : std::string::npos;
        std::string piece = (part < 3)
            ? ((dot == std::string::npos) ? std::string() : host.substr(pos, dot - pos))
            : host.substr(pos);
        if (piece.empty() || piece.size() > 3) return false;
        if (piece.size() > 1 && piece[0] == '0') return false; // reject leading zeros
        unsigned val = 0;
        for (char c : piece) {
            if (c < '0' || c > '9') return false;
            val = val * 10u + static_cast<unsigned>(c - '0');
        }
        if (val > 255u) return false;
        octets[part] = val;
        if (part < 3) {
            if (dot == std::string::npos) return false;
            pos = dot + 1;
        }
    }
    return true;
}

bool isPrivateIpv4(const std::string& host) {
    unsigned o[4] = {0, 0, 0, 0};
    if (!parseIpv4Strict(host, o)) return false;
    if (o[0] == 10) return true;
    if (o[0] == 192 && o[1] == 168) return true;
    if (o[0] == 172 && o[1] >= 16 && o[1] <= 31) return true;
    return false;
}

bool isValidProxyUrl(const std::string& url, bool& outIsPlainHttp) {
    outIsPlainHttp = false;
    if (url.empty() || url.size() > 256) return false;
    if (url.rfind("https://", 0) == 0) {
        return !extractAuthorityHost(url, 8).empty();
    }
    if (url.rfind("http://", 0) == 0) {
        std::string host = extractAuthorityHost(url, 7);
        if (isPrivateIpv4(host)) {
            outIsPlainHttp = true;
            return true;
        }
    }
    return false;
}

bool hostMatchesSuffix(const std::string& host, const char* suffix) {
    if (host.empty()) return false;
    std::string suf(suffix);
    if (host == suf) return true;
    if (host.size() > suf.size() + 1 &&
        host[host.size() - suf.size() - 1] == '.' &&
        host.compare(host.size() - suf.size(), suf.size(), suf) == 0) {
        return true;
    }
    return false;
}

bool isAllowedAudioStreamUrl(const std::string& url) {
    std::string host = extractHttpsHost(url);
    return hostMatchesSuffix(host, "googlevideo.com");
}

bool isAllowedThumbnailUrl(const std::string& url) {
    std::string host = extractHttpsHost(url);
    return hostMatchesSuffix(host, "ytimg.com") ||
           hostMatchesSuffix(host, "googleusercontent.com") ||
           hostMatchesSuffix(host, "ggpht.com");
}

std::vector<std::string> buildWebRemixHeaders() {
    std::vector<std::string> headers = {
        "Origin: https://music.youtube.com",
        "Referer: https://music.youtube.com/",
        "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:136.0) Gecko/20100101 Firefox/136.0",
        "X-YouTube-Client-Name: 67",
        "X-YouTube-Client-Version: 1.20260707.12.00"
    };
    auto auth = YtmAuth::buildAuthHeaders();
    headers.insert(headers.end(), auth.begin(), auth.end());
    return headers;
}

std::string buildWebRemixContext() {
    return R"("context":{"client":{"clientName":"WEB_REMIX","clientVersion":"1.20260707.12.00","hl":"en","gl":"US"}})";
}

std::string buildVisionOsContext() {
    return R"JSON("context":{"client":{"clientName":"VISIONOS","clientVersion":"1.02","deviceMake":"Apple","deviceModel":"RealityDevice17,1","userAgent":"Mozilla/5.0 (Macintosh; Intel Mac OS X 15_7_3) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/26.0 Safari/605.1.15","osName":"visionOS","osVersion":"26.5.23O471","hl":"en","gl":"US"}})JSON";
}

std::string buildAndroidVrContext() {
    return R"JSON("context":{"client":{"clientName":"ANDROID_VR","clientVersion":"1.60.19","deviceMake":"Oculus","deviceModel":"Quest 3","androidSdkVersion":32,"userAgent":"com.google.android.apps.youtube.vr.oculus/1.60.19 (Linux; U; Android 12L; eureka-user Build/SQ3A.220605.009.A1) gzip","osName":"Android","osVersion":"12L","hl":"en","gl":"US"}})JSON";
}

std::string buildIosContext() {
    return R"JSON("context":{"client":{"clientName":"IOS","clientVersion":"21.26.4","deviceMake":"Apple","deviceModel":"iPhone16,2","userAgent":"com.google.ios.youtube/21.26.4 (iPhone16,2; U; CPU iOS 18_3_2 like Mac OS X;)","osName":"iPhone","osVersion":"18.3.2.22D82","hl":"en","gl":"US"}})JSON";
}

std::string escapeJsonString(const std::string& input) {
    json_t* s = json_stringn(input.data(), input.size());
    if (!s) return "\"\"";
    char* dumped = json_dumps(s, JSON_ENCODE_ANY);
    std::string result = dumped ? dumped : "\"\"";
    if (dumped) free(dumped);
    json_decref(s);
    return result;
}

double parseDurationText(const std::string& text) {
    long long parts[3] = {0, 0, 0};
    int count = 0;
    size_t start = 0;
    while (start < text.size()) {
        if (count >= 3) return 0.0;
        size_t colon = text.find(':', start);
        std::string token = (colon == std::string::npos)
            ? text.substr(start)
            : text.substr(start, colon - start);
        if (token.empty() || token.size() > 4) return 0.0;
        for (char c : token) {
            if (c < '0' || c > '9') return 0.0;
        }
        parts[count++] = std::strtoll(token.c_str(), nullptr, 10);
        if (colon == std::string::npos) break;
        start = colon + 1;
    }
    if (count == 2) return static_cast<double>(parts[0] * 60LL + parts[1]);
    if (count == 3) return static_cast<double>(parts[0] * 3600LL + parts[1] * 60LL + parts[2]);
    return 0.0;
}

std::string extractRunsText(json_t* obj) {
    if (!obj) return {};
    json_t* simple = json_object_get(obj, "simpleText");
    if (json_is_string(simple)) {
        std::string s = json_string_value(simple);
        if (s.size() > 256) s.resize(256);
        return s;
    }
    json_t* runs = json_object_get(obj, "runs");
    if (!json_is_array(runs)) return {};
    std::string out;
    size_t idx = 0;
    json_t* item = nullptr;
    json_array_foreach(runs, idx, item) {
        json_t* txt = json_object_get(item, "text");
        if (json_is_string(txt)) {
            out += json_string_value(txt);
            if (out.size() > 256) {
                out.resize(256);
                break;
            }
        }
    }
    return out;
}

void collectMusicItems(json_t* node, std::vector<Track>& out, size_t maxItems,
                       int depth, size_t& visited) {
    if (!node || out.size() >= maxItems || depth > kMaxJsonDepth || visited >= kMaxJsonNodes) {
        return;
    }
    ++visited;

    if (json_is_object(node)) {
        json_t* renderer = json_object_get(node, "musicResponsiveListItemRenderer");
        if (json_is_object(renderer)) {
            std::string videoId;
            json_t* pid = json_object_get(renderer, "playlistItemData");
            if (json_is_object(pid)) {
                json_t* vid = json_object_get(pid, "videoId");
                if (json_is_string(vid)) videoId = json_string_value(vid);
            }
            if (videoId.empty()) {
                json_t* overlay = json_object_get(renderer, "overlay");
                if (overlay) {
                    json_t* r = json_object_get(overlay, "musicItemThumbnailOverlayRenderer");
                    json_t* c = r ? json_object_get(r, "content") : nullptr;
                    json_t* pb = c ? json_object_get(c, "musicPlayButtonRenderer") : nullptr;
                    json_t* nav = pb ? json_object_get(pb, "playNavigationEndpoint") : nullptr;
                    json_t* we = nav ? json_object_get(nav, "watchEndpoint") : nullptr;
                    json_t* vid = we ? json_object_get(we, "videoId") : nullptr;
                    if (json_is_string(vid)) videoId = json_string_value(vid);
                }
            }

            if (isValidVideoId(videoId)) {
                Track tr;
                tr.id = videoId;
                tr.source = TrackSource::YouTubeMusic;
                tr.format = AudioFormat::Opus;

                const std::string baseCache = std::string(SdLibrary::kCacheDir) + "/" +
                                              SdLibrary::sanitizeFilename(videoId);
                for (const char* ext : {".webm", ".opus", ".mp3", ".wav"}) {
                    std::string cachePath = baseCache + ext;
                    struct stat st {};
                    if (stat(cachePath.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 1024) {
                        AudioFormat cachedFmt = AudioFormat::Unknown;
                        if (detectAudioMagic(cachePath, cachedFmt)) {
                            tr.localPath = cachePath;
                            tr.cached = true;
                            tr.format = cachedFmt;
                            break;
                        }
                    }
                }

                json_t* cols = json_object_get(renderer, "flexColumns");
                if (json_is_array(cols)) {
                    size_t n = json_array_size(cols);
                    if (n > 0) {
                        json_t* c0 = json_object_get(json_array_get(cols, 0), "musicResponsiveListItemFlexColumnRenderer");
                        if (c0) tr.title = extractRunsText(json_object_get(c0, "text"));
                    }
                    if (n > 1) {
                        json_t* c1 = json_object_get(json_array_get(cols, 1), "musicResponsiveListItemFlexColumnRenderer");
                        json_t* textObj = c1 ? json_object_get(c1, "text") : nullptr;
                        json_t* runs = textObj ? json_object_get(textObj, "runs") : nullptr;
                        if (json_is_array(runs)) {
                            size_t rIdx = 0;
                            json_t* rItem = nullptr;
                            std::vector<std::string> parts;
                            json_array_foreach(runs, rIdx, rItem) {
                                json_t* t = json_object_get(rItem, "text");
                                if (!json_is_string(t)) continue;
                                std::string s = json_string_value(t);
                                if (s == " \xE2\x80\xA2 " || s == " • " || s == "Song" || s == "Video") continue;
                                double dur = parseDurationText(s);
                                if (dur > 0.0) {
                                    tr.durationSec = dur;
                                } else if (parts.size() < 4) {
                                    parts.push_back(s);
                                }
                            }
                            if (!parts.empty()) tr.artist = parts[0];
                            if (parts.size() > 1) tr.album = parts[1];
                        }
                    }
                }

                json_t* thumbObj = json_object_get(renderer, "thumbnail");
                json_t* mtr = thumbObj ? json_object_get(thumbObj, "musicThumbnailRenderer") : nullptr;
                json_t* inner = mtr ? json_object_get(mtr, "thumbnail") : nullptr;
                json_t* thumbs = inner ? json_object_get(inner, "thumbnails") : nullptr;
                if (json_is_array(thumbs) && json_array_size(thumbs) > 0) {
                    json_t* best = json_array_get(thumbs, json_array_size(thumbs) - 1);
                    json_t* u = best ? json_object_get(best, "url") : nullptr;
                    if (json_is_string(u)) {
                        std::string candidate = json_string_value(u);
                        if (isAllowedThumbnailUrl(candidate)) {
                            tr.thumbnailUrl = std::move(candidate);
                        }
                    }
                }
                if (tr.thumbnailUrl.empty()) {
                    tr.thumbnailUrl = "https://i.ytimg.com/vi/" + videoId + "/hqdefault.jpg";
                }

                if (tr.artist.empty()) tr.artist = "YouTube Music";
                if (!tr.title.empty()) {
                    out.push_back(std::move(tr));
                    return;
                }
            }
        }

        const char* key = nullptr;
        json_t* val = nullptr;
        json_object_foreach(node, key, val) {
            collectMusicItems(val, out, maxItems, depth + 1, visited);
            if (out.size() >= maxItems || visited >= kMaxJsonNodes) return;
        }
    } else if (json_is_array(node)) {
        size_t idx = 0;
        json_t* val = nullptr;
        json_array_foreach(node, idx, val) {
            collectMusicItems(val, out, maxItems, depth + 1, visited);
            if (out.size() >= maxItems || visited >= kMaxJsonNodes) return;
        }
    }
}

void appendPlaylistUnique(std::vector<Playlist>& out, Playlist&& pl) {
    if (pl.browseId.empty() || pl.browseId.size() > 128 || pl.browseId == "VLLM" || pl.title.empty()) {
        return;
    }
    for (const auto& existing : out) {
        if (existing.browseId == pl.browseId) return;
    }
    out.push_back(std::move(pl));
}

std::string extractBrowseIdFromRuns(json_t* textObj) {
    if (!json_is_object(textObj)) return {};
    json_t* runs = json_object_get(textObj, "runs");
    if (!json_is_array(runs)) return {};
    size_t idx = 0;
    json_t* item = nullptr;
    json_array_foreach(runs, idx, item) {
        json_t* nav = json_object_get(item, "navigationEndpoint");
        json_t* be = nav ? json_object_get(nav, "browseEndpoint") : nullptr;
        json_t* bid = be ? json_object_get(be, "browseId") : nullptr;
        if (json_is_string(bid)) {
            return json_string_value(bid);
        }
    }
    return {};
}

bool isPlaylistBrowseId(const std::string& id) {
    return id.rfind("VL", 0) == 0 || id.rfind("PL", 0) == 0 ||
           id.rfind("MPREb_", 0) == 0 || id.rfind("OLAK5uy_", 0) == 0;
}

void collectPlaylists(json_t* node, std::vector<Playlist>& out, size_t maxItems,
                      int depth, size_t& visited) {
    if (!node || out.size() >= maxItems || depth > kMaxJsonDepth || visited >= kMaxJsonNodes) {
        return;
    }
    ++visited;

    if (json_is_object(node)) {
        json_t* card = json_object_get(node, "musicTwoRowItemRenderer");
        if (json_is_object(card)) {
            std::string browseId;
            json_t* nav = json_object_get(card, "navigationEndpoint");
            json_t* be = nav ? json_object_get(nav, "browseEndpoint") : nullptr;
            json_t* bid = be ? json_object_get(be, "browseId") : nullptr;
            if (json_is_string(bid)) {
                browseId = json_string_value(bid);
            } else {
                browseId = extractBrowseIdFromRuns(json_object_get(card, "title"));
            }
            if (isPlaylistBrowseId(browseId)) {
                Playlist pl;
                pl.browseId = std::move(browseId);
                pl.title = extractRunsText(json_object_get(card, "title"));
                pl.subtitle = extractRunsText(json_object_get(card, "subtitle"));
                appendPlaylistUnique(out, std::move(pl));
                return;
            }
            // Do not prune subtree if no playlist browseId was found on this card
        }

        json_t* row = json_object_get(node, "musicResponsiveListItemRenderer");
        if (json_is_object(row)) {
            std::string browseId;
            json_t* nav = json_object_get(row, "navigationEndpoint");
            json_t* be = nav ? json_object_get(nav, "browseEndpoint") : nullptr;
            json_t* bid = be ? json_object_get(be, "browseId") : nullptr;
            if (json_is_string(bid)) {
                browseId = json_string_value(bid);
            }

            std::string title, subtitle;
            json_t* cols = json_object_get(row, "flexColumns");
            if (json_is_array(cols)) {
                size_t n = json_array_size(cols);
                if (n > 0) {
                    json_t* c0 = json_object_get(json_array_get(cols, 0), "musicResponsiveListItemFlexColumnRenderer");
                    json_t* t0 = c0 ? json_object_get(c0, "text") : nullptr;
                    if (t0) {
                        title = extractRunsText(t0);
                        if (browseId.empty()) browseId = extractBrowseIdFromRuns(t0);
                    }
                }
                if (n > 1) {
                    json_t* c1 = json_object_get(json_array_get(cols, 1), "musicResponsiveListItemFlexColumnRenderer");
                    json_t* t1 = c1 ? json_object_get(c1, "text") : nullptr;
                    if (t1) {
                        subtitle = extractRunsText(t1);
                        if (browseId.empty()) browseId = extractBrowseIdFromRuns(t1);
                    }
                }
            }
            if (isPlaylistBrowseId(browseId) && !title.empty()) {
                Playlist pl;
                pl.browseId = std::move(browseId);
                pl.title = std::move(title);
                pl.subtitle = std::move(subtitle);
                appendPlaylistUnique(out, std::move(pl));
                return;
            }
            // Do not prune subtree if no playlist browseId was found on this row
        }

        const char* key = nullptr;
        json_t* val = nullptr;
        json_object_foreach(node, key, val) {
            collectPlaylists(val, out, maxItems, depth + 1, visited);
            if (out.size() >= maxItems || visited >= kMaxJsonNodes) return;
        }
    } else if (json_is_array(node)) {
        size_t idx = 0;
        json_t* val = nullptr;
        json_array_foreach(node, idx, val) {
            collectPlaylists(val, out, maxItems, depth + 1, visited);
            if (out.size() >= maxItems || visited >= kMaxJsonNodes) return;
        }
    }
}

} // namespace

void YtmApi::setProxy(const std::string& url, const std::string& token) {
    ensureProxyLock();
    LightLock_Lock(&g_proxyLock);
    g_proxyUrl = url;
    while (!g_proxyUrl.empty() && g_proxyUrl.back() == '/') {
        g_proxyUrl.pop_back();
    }
    if (!g_proxyToken.empty()) {
        mbedtls_platform_zeroize(&g_proxyToken[0], g_proxyToken.size());
    }
    g_proxyToken = token;
    for (unsigned char c : g_proxyToken) {
        if (c <= 0x20 || c == 0x7F) { // control/space in token breaks header safety
            g_proxyToken.clear();
            break;
        }
    }
    LightLock_Unlock(&g_proxyLock);
}

bool YtmApi::hasProxy() {
    ensureProxyLock();
    LightLock_Lock(&g_proxyLock);
    bool dummy = false;
    bool ok = isValidProxyUrl(g_proxyUrl, dummy);
    LightLock_Unlock(&g_proxyLock);
    return ok;
}

std::vector<Track> YtmApi::searchSongs(const std::string& query, std::string* outError,
                                       std::atomic<bool>* cancelFlag) {
    std::vector<Track> results;
    if (query.empty()) {
        if (outError) *outError = "Empty search query";
        return results;
    }
    if (cancelFlag && cancelFlag->load()) {
        if (outError) *outError = "Cancelled";
        return results;
    }

    std::string payload = "{" + buildWebRemixContext() +
        ",\"query\":" + escapeJsonString(query) +
        ",\"params\":\"EgWKAQIIAWoKEAkQBRAKEAMQBA%3D%3D\"}";

    HttpResponse resp = HttpClient::postJson(kSearchUrl, payload, buildWebRemixHeaders(), 15, cancelFlag);
    if (!resp.ok()) {
        if (outError) *outError = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
        return results;
    }

    if (!jsonNestingOk(resp.body)) {
        if (outError) *outError = "JSON too deep";
        return results;
    }
    json_error_t jerr {};
    json_t* root = json_loadb(resp.body.data(), resp.body.size(), 0, &jerr);
    if (!root) {
        if (outError) *outError = "JSON parse error";
        return results;
    }

    size_t visited = 0;
    collectMusicItems(root, results, 20, 0, visited);
    json_decref(root);
    if (results.empty() && outError) *outError = "No tracks found";
    return results;
}

std::vector<Track> YtmApi::fetchHomeFeed(std::string* outError, std::atomic<bool>* cancelFlag) {
    std::vector<Track> results;
    if (cancelFlag && cancelFlag->load()) {
        if (outError) *outError = "Cancelled";
        return results;
    }
    const char* browseId = YtmAuth::isSignedIn() ? "FEmusic_home" : "FEmusic_charts";
    std::string payload = "{" + buildWebRemixContext() + ",\"browseId\":\"" + browseId + "\"}";

    HttpResponse resp = HttpClient::postJson(kBrowseUrl, payload, buildWebRemixHeaders(), 15, cancelFlag);
    if (!resp.ok()) {
        if (outError) *outError = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
        return results;
    }

    if (!jsonNestingOk(resp.body)) {
        if (outError) *outError = "JSON too deep";
        return results;
    }
    json_error_t jerr {};
    json_t* root = json_loadb(resp.body.data(), resp.body.size(), 0, &jerr);
    if (!root) {
        if (outError) *outError = "JSON parse error";
        return results;
    }

    size_t visited = 0;
    collectMusicItems(root, results, 25, 0, visited);
    json_decref(root);
    if (results.empty() && outError) *outError = "No tracks found";
    return results;
}

std::vector<Playlist> YtmApi::fetchLibraryPlaylists(std::string* outError,
                                                    std::atomic<bool>* cancelFlag) {
    std::vector<Playlist> results;
    if (!YtmAuth::isSignedIn()) {
        if (outError) *outError = "Not signed in (missing cookies.txt)";
        return results;
    }

    results.push_back({"VLLM", "Liked Songs", "Your liked YouTube Music tracks"});

    static constexpr const char* kBrowseIds[2] = {
        "FEmusic_liked_playlists",
        "FEmusic_library_landing"
    };
    std::string lastErr;
    for (const char* bid : kBrowseIds) {
        std::string payload = "{" + buildWebRemixContext() + ",\"browseId\":\"" + bid + "\"}";
        if (cancelFlag && cancelFlag->load()) {
            lastErr = "Cancelled";
            break;
        }
        HttpResponse resp = HttpClient::postJson(kBrowseUrl, payload, buildWebRemixHeaders(), 15, cancelFlag);
        if (!resp.ok()) {
            lastErr = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
            continue;
        }

        if (!jsonNestingOk(resp.body)) {
            lastErr = "JSON too deep";
            continue;
        }
        json_error_t jerr {};
        json_t* root = json_loadb(resp.body.data(), resp.body.size(), 0, &jerr);
        if (!root) {
            lastErr = "Library JSON parse error";
            continue;
        }

        size_t visited = 0;
        collectPlaylists(root, results, 40, 0, visited);
        json_decref(root);
        if (results.size() > 1) {
            return results;
        }
    }

    if (results.size() <= 1 && outError) {
        *outError = !lastErr.empty()
            ? lastErr
            : "No user playlists found (try AuthUser in Settings)";
    }
    return results;
}

std::vector<Track> YtmApi::fetchPlaylistTracks(const std::string& browseId, std::string* outError,
                                               std::atomic<bool>* cancelFlag) {
    std::vector<Track> results;
    if (browseId.empty() || browseId.size() > 128) {
        if (outError) *outError = "Invalid playlist id";
        return results;
    }
    if (cancelFlag && cancelFlag->load()) {
        if (outError) *outError = "Cancelled";
        return results;
    }

    std::string bid = browseId;
    if (bid.rfind("PL", 0) == 0 || bid.rfind("LM", 0) == 0) {
        bid = "VL" + bid;
    }

    std::string payload = "{" + buildWebRemixContext() + ",\"browseId\":" + escapeJsonString(bid) + "}";
    HttpResponse resp = HttpClient::postJson(kBrowseUrl, payload, buildWebRemixHeaders(), 15, cancelFlag);
    if (!resp.ok()) {
        if (outError) *outError = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
        return results;
    }

    if (!jsonNestingOk(resp.body)) {
        if (outError) *outError = "JSON too deep";
        return results;
    }
    json_error_t jerr {};
    json_t* root = json_loadb(resp.body.data(), resp.body.size(), 0, &jerr);
    if (!root) {
        if (outError) *outError = "Playlist JSON parse error";
        return results;
    }

    size_t visited = 0;
    collectMusicItems(root, results, 100, 0, visited);
    json_decref(root);
    if (results.empty() && outError) *outError = "No tracks found";
    return results;
}

namespace {

struct PlayerClientProfile {
    const char* tag;
    std::string context;
    const char* userAgent;
    std::vector<std::string> headers;
};

std::vector<PlayerClientProfile> buildPlayerProfiles() {
    // VISIONOS does not require a GVS PO Token or JS deciphering, and returns direct WebM/Opus URLs.
    // ANDROID_VR (1.60.19) and IOS serve as fallbacks. Never attach web cookies/SAPISIDHASH here.
    static constexpr const char* kVisionOsUa =
        "Mozilla/5.0 (Macintosh; Intel Mac OS X 15_7_3) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/26.0 Safari/605.1.15";
    static constexpr const char* kAndroidVrUa =
        "com.google.android.apps.youtube.vr.oculus/1.60.19 (Linux; U; Android 12L; eureka-user Build/SQ3A.220605.009.A1) gzip";
    static constexpr const char* kIosUa =
        "com.google.ios.youtube/21.26.4 (iPhone16,2; U; CPU iOS 18_3_2 like Mac OS X;)";

    return {
        {
            "V",
            buildVisionOsContext(),
            kVisionOsUa,
            {
                "X-YouTube-Client-Name: 101",
                "X-YouTube-Client-Version: 1.02",
                std::string("User-Agent: ") + kVisionOsUa
            }
        },
        {
            "VR",
            buildAndroidVrContext(),
            kAndroidVrUa,
            {
                "X-YouTube-Client-Name: 28",
                "X-YouTube-Client-Version: 1.60.19",
                std::string("User-Agent: ") + kAndroidVrUa
            }
        },
        {
            "iOS",
            buildIosContext(),
            kIosUa,
            {
                "X-YouTube-Client-Name: 5",
                "X-YouTube-Client-Version: 21.26.4",
                std::string("User-Agent: ") + kIosUa
            }
        }
    };
}

bool resolveStreamWithProfile(const PlayerClientProfile& profile,
                              const std::string& videoId,
                              std::string& outUrl,
                              AudioFormat& outFormat,
                              double& outDurationSec,
                              std::string& outError,
                              std::atomic<bool>* cancelFlag = nullptr) {
    std::string payload = "{" + profile.context +
        ",\"videoId\":" + escapeJsonString(videoId) +
        ",\"contentCheckOk\":true,\"racyCheckOk\":true}";

    HttpResponse resp = HttpClient::postJson(kPlayerUrl, payload, profile.headers, 15, cancelFlag);
    if (!resp.ok()) {
        outError = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
        return false;
    }

    if (!jsonNestingOk(resp.body)) {
        outError = "JSON too deep";
        return false;
    }
    json_error_t jerr {};
    json_t* root = json_loadb(resp.body.data(), resp.body.size(), 0, &jerr);
    if (!root) {
        outError = "JSON err";
        return false;
    }

    json_t* details = json_object_get(root, "videoDetails");
    if (json_is_object(details)) {
        json_t* len = json_object_get(details, "lengthSeconds");
        if (json_is_string(len)) {
            double d = std::strtod(json_string_value(len), nullptr);
            if (std::isfinite(d) && d >= 0.0 && d <= 86400.0) {
                outDurationSec = d;
            }
        }
    }

    json_t* sd = json_object_get(root, "streamingData");
    json_t* formats = sd ? json_object_get(sd, "adaptiveFormats") : nullptr;
    if (!json_is_array(formats)) {
        json_t* ps = json_object_get(root, "playabilityStatus");
        json_t* st = ps ? json_object_get(ps, "status") : nullptr;
        json_t* reason = ps ? json_object_get(ps, "reason") : nullptr;
        std::string msg = json_is_string(st) ? json_string_value(st) : "no fmts";
        if (json_is_string(reason)) {
            msg += " (";
            msg += json_string_value(reason);
            msg += ")";
        }
        outError = std::move(msg);
        json_decref(root);
        return false;
    }

    std::string bestUrl;
    int64_t bestBitrate = -1;
    AudioFormat bestFmt = AudioFormat::Unknown;

    size_t idx = 0;
    json_t* item = nullptr;
    json_array_foreach(formats, idx, item) {
        json_t* mime = json_object_get(item, "mimeType");
        json_t* url = json_object_get(item, "url");
        if (!json_is_string(mime) || !json_is_string(url)) continue;

        std::string candidateUrl = json_string_value(url);
        if (!isAllowedAudioStreamUrl(candidateUrl)) continue;

        std::string m = json_string_value(mime);
        if (m.find("audio/") == std::string::npos) continue;

        int64_t bitrate = 0;
        json_t* br = json_object_get(item, "bitrate");
        if (json_is_integer(br)) bitrate = static_cast<int64_t>(json_integer_value(br));

        AudioFormat fmt = AudioFormat::Unknown;
        if (m.find("opus") != std::string::npos) {
            fmt = AudioFormat::Opus;
        } else if (m.find("mpeg") != std::string::npos || m.find("mp3") != std::string::npos) {
            fmt = AudioFormat::Mp3;
        }
        if (fmt == AudioFormat::Unknown) continue;

        // Q4: Fix dead MP3 selection — prefer Opus over MP3, and highest bitrate within same format
        if (bestFmt == AudioFormat::Unknown ||
            (fmt == AudioFormat::Opus && bestFmt != AudioFormat::Opus) ||
            (fmt == bestFmt && bitrate > bestBitrate)) {
            bestUrl = std::move(candidateUrl);
            bestBitrate = bitrate;
            bestFmt = fmt;
        }
    }

    json_decref(root);
    if (bestUrl.empty()) {
        outError = "no url";
        return false;
    }

    outUrl = std::move(bestUrl);
    outFormat = bestFmt;
    return true;
}

// Q4: Verify downloaded audio starts with valid WebM/Ogg/MP3/WAV magic bytes (reject HTML error pages)
bool detectAudioMagic(const std::string& path, AudioFormat& outFmt) {
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) return false;
    unsigned char hdr[12]{};
    size_t n = fread(hdr, 1, sizeof(hdr), fp);
    fclose(fp);
    if (n < 4) return false;

    // WebM / Matroska EBML header (1A 45 DF A3)
    if (hdr[0] == 0x1A && hdr[1] == 0x45 && hdr[2] == 0xDF && hdr[3] == 0xA3) {
        outFmt = AudioFormat::Opus;
        return true;
    }
    // Ogg Opus ("OggS")
    if (hdr[0] == 'O' && hdr[1] == 'g' && hdr[2] == 'g' && hdr[3] == 'S') {
        outFmt = AudioFormat::Opus;
        return true;
    }
    // MP3 ("ID3" or MPEG frame sync; reject reserved version/layer values)
    unsigned mp3Version = (static_cast<unsigned>(hdr[1]) >> 3) & 0x3u;
    unsigned mp3Layer = (static_cast<unsigned>(hdr[1]) >> 1) & 0x3u;
    if ((hdr[0] == 'I' && hdr[1] == 'D' && hdr[2] == '3') ||
        (hdr[0] == 0xFF && (hdr[1] & 0xE0) == 0xE0 && mp3Version != 0x1u && mp3Layer != 0x0u)) {
        outFmt = AudioFormat::Mp3;
        return true;
    }
    // WAV ("RIFF" + "WAVE" so AVI and other RIFF containers are rejected)
    if (n >= 12 && hdr[0] == 'R' && hdr[1] == 'I' && hdr[2] == 'F' && hdr[3] == 'F' &&
        hdr[8] == 'W' && hdr[9] == 'A' && hdr[10] == 'V' && hdr[11] == 'E') {
        outFmt = AudioFormat::Wav;
        return true;
    }
    return false;
}

} // namespace

bool YtmApi::resolveAudioStream(const std::string& videoId,
                                std::string& outUrl,
                                AudioFormat& outFormat,
                                double& outDurationSec,
                                std::string* outError,
                                std::atomic<bool>* cancelFlag) {
    if (!isValidVideoId(videoId)) {
        if (outError) *outError = "Invalid videoId";
        return false;
    }

    std::string summary;
    for (const auto& profile : buildPlayerProfiles()) {
        if (cancelFlag && cancelFlag->load()) {
            if (outError) *outError = "Cancelled";
            return false;
        }
        std::string err;
        if (resolveStreamWithProfile(profile, videoId, outUrl, outFormat, outDurationSec, err, cancelFlag)) {
            return true;
        }
        if (!summary.empty()) summary += "/";
        summary += std::string(profile.tag) + ":" + err;
    }

    if (outError) *outError = summary.empty() ? "No verified audio stream found" : summary;
    return false;
}

bool YtmApi::downloadTrack(Track& track,
                           bool savePermanent,
                           std::atomic<bool>* cancelFlag,
                           std::string* outError,
                           std::function<void(size_t, size_t)> onProgress) {
    SdLibrary::ensureDirectories();

    if (!isValidVideoId(track.id)) {
        if (outError) *outError = "Invalid videoId";
        return false;
    }

    std::string destDir = savePermanent ? SdLibrary::kMusicDir : SdLibrary::kCacheDir;
    std::string filename = savePermanent
        ? SdLibrary::sanitizeFilename(track.artist + " - " + track.title)
        : SdLibrary::sanitizeFilename(track.id);

    // Option A: If a self-hosted audio proxy is configured, download directly from <proxy>/stream/<videoId>
    std::string proxyUrl;
    std::string proxyToken;
    ensureProxyLock();
    LightLock_Lock(&g_proxyLock);
    proxyUrl = g_proxyUrl;
    proxyToken = g_proxyToken;
    LightLock_Unlock(&g_proxyLock);
    struct TokenZeroizer {
        std::string& s;
        ~TokenZeroizer() {
            if (!s.empty()) mbedtls_platform_zeroize(&s[0], s.size());
        }
    };
    TokenZeroizer tokenGuard{proxyToken};

    bool allowPlainHttp = false;
    if (isValidProxyUrl(proxyUrl, allowPlainHttp)) {
        std::vector<std::string> hdrs;
        if (!proxyToken.empty()) {
            hdrs.push_back("X-Proxy-Token: " + proxyToken);
        }
        if (cancelFlag && cancelFlag->load()) {
            if (outError) *outError = "Cancelled";
            return false;
        }
        HttpResponse health = HttpClient::get(proxyUrl + "/health", hdrs, 5, cancelFlag, allowPlainHttp);
        if (!health.ok()) {
            if (outError) {
                *outError = "Proxy health check failed: " +
                    (health.error.empty() ? ("HTTP " + std::to_string(health.statusCode)) : health.error);
            }
            return false;
        }
        std::string streamUrl = proxyUrl + "/stream/" + track.id;
        std::string probePath = destDir + "/" + filename + ".dlprobe";
        std::string dlErr;
        if (HttpClient::downloadToFile(streamUrl, probePath, HttpClient::kDefaultMaxDownloadBytes,
                                       cancelFlag, onProgress, &dlErr, "YTM-3DS/1.1",
                                       hdrs, allowPlainHttp)) {
            AudioFormat detected = AudioFormat::Unknown;
            if (!detectAudioMagic(probePath, detected)) {
                remove(probePath.c_str());
                if (outError) *outError = "Proxy returned non-audio data";
                return false;
            }
            const char* ext = ".webm";
            if (detected == AudioFormat::Mp3) ext = ".mp3";
            else if (detected == AudioFormat::Wav) ext = ".wav";
            std::string destPath = destDir + "/" + filename + ext;
            if (rename(probePath.c_str(), destPath.c_str()) != 0) {
                remove(destPath.c_str());
                if (rename(probePath.c_str(), destPath.c_str()) != 0) {
                    remove(probePath.c_str());
                    if (outError) *outError = "Proxy: failed to save audio";
                    return false;
                }
            }
            track.streamUrl = streamUrl;
            track.format = detected;
            track.localPath = destPath;
            track.cached = true;
            return true;
        }
        if (outError) *outError = "Proxy: " + (dlErr.empty() ? "download failed" : dlErr);
        return false;
    }

    // Fallback: direct InnerTube extraction (often gated by YouTube PO Tokens in 2026)
    std::string summary;
    for (const auto& profile : buildPlayerProfiles()) {
        if (cancelFlag && cancelFlag->load()) {
            if (outError) *outError = "Cancelled";
            return false;
        }

        std::string url;
        AudioFormat fmt = track.format;
        double dur = track.durationSec;
        std::string resErr;
        if (!resolveStreamWithProfile(profile, track.id, url, fmt, dur, resErr, cancelFlag)) {
            if (!summary.empty()) summary += "/";
            summary += std::string(profile.tag) + ":" + resErr;
            continue;
        }

        track.streamUrl = url;
        track.format = fmt;
        if (dur > 0.0) track.durationSec = dur;

        std::string ext = ".opus";
        if (fmt == AudioFormat::Mp3) {
            ext = ".mp3";
        } else if (url.find("webm") != std::string::npos) {
            ext = ".webm";
        }
        std::string destPath = destDir + "/" + filename + ext;

        std::string probePath = destPath + ".probe";
        std::string dlErr;
        if (HttpClient::downloadToFile(url, probePath, HttpClient::kDefaultMaxDownloadBytes,
                                       cancelFlag, onProgress, &dlErr, profile.userAgent)) {
            AudioFormat detected = AudioFormat::Unknown;
            if (detectAudioMagic(probePath, detected)) {
                if (rename(probePath.c_str(), destPath.c_str()) != 0) {
                    remove(destPath.c_str());
                    if (rename(probePath.c_str(), destPath.c_str()) != 0) {
                        remove(probePath.c_str());
                        dlErr = "bad audio";
                    } else {
                        track.format = detected;
                        track.localPath = destPath;
                        track.cached = true;
                        return true;
                    }
                } else {
                    track.format = detected;
                    track.localPath = destPath;
                    track.cached = true;
                    return true;
                }
            } else {
                remove(probePath.c_str());
                dlErr = "bad audio";
            }
        }
        if (!summary.empty()) summary += "/";
        summary += std::string(profile.tag) + ":" + (dlErr.empty() ? "DL err" : dlErr);
        if (cancelFlag && cancelFlag->load()) break;
    }

    if (outError) {
        *outError = summary.empty() ? "Set Proxy in Wi-Fi Portal" : (summary + " (set Proxy)");
    }
    return false;
}

std::vector<LyricLine> YtmApi::fetchSyncedLyrics(const Track& track, std::atomic<bool>* cancelFlag) {
    auto local = SdLibrary::loadLyricsForTrack(track);
    if (!local.empty()) return local;

    if (track.title.empty()) return {};

    std::string url = "https://lrclib.net/api/get?track_name=" + HttpClient::urlEncode(track.title);
    if (!track.artist.empty() && track.artist != "SD Card" && track.artist != "YouTube Music") {
        url += "&artist_name=" + HttpClient::urlEncode(track.artist);
    }

    HttpResponse resp = HttpClient::get(url, {"Accept: application/json"}, 10, cancelFlag);
    if (!resp.ok()) return {};

    if (!jsonNestingOk(resp.body)) return {};
    json_error_t jerr {};
    json_t* root = json_loadb(resp.body.data(), resp.body.size(), 0, &jerr);
    if (!root || !json_is_object(root)) {
        if (root) json_decref(root);
        return {};
    }

    std::string lrc;
    json_t* synced = json_object_get(root, "syncedLyrics");
    if (json_is_string(synced) && json_string_value(synced)[0]) {
        const char* val = json_string_value(synced);
        size_t len = json_string_length(synced);
        if (len <= kMaxLyricsBytes) {
            lrc.assign(val, len);
        }
    }
    json_decref(root);

    if (lrc.empty()) return {};
    SdLibrary::saveLyricsForTrack(track, lrc);
    return SdLibrary::parseLrcText(lrc);
}

namespace {

bool isJpegFile(const std::string& path) {
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) return false;
    unsigned char hdr[3]{};
    size_t n = fread(hdr, 1, sizeof(hdr), fp);
    fclose(fp);
    return n == 3 && hdr[0] == 0xFF && hdr[1] == 0xD8 && hdr[2] == 0xFF;
}

} // namespace

std::string YtmApi::fetchThumbnailToCache(const Track& track, std::atomic<bool>* cancelFlag) {
    if (!isValidVideoId(track.id)) return {};
    SdLibrary::ensureDirectories();

    std::string cachePath = std::string(SdLibrary::kCacheDir) + "/" +
                            SdLibrary::sanitizeFilename(track.id) + ".jpg";
    struct stat st {};
    if (stat(cachePath.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 256 &&
        isJpegFile(cachePath)) {
        return cachePath;
    }

    std::string url = track.thumbnailUrl;
    if (url.empty() && track.source == TrackSource::YouTubeMusic) {
        url = "https://i.ytimg.com/vi/" + track.id + "/hqdefault.jpg";
    }
    if (!isAllowedThumbnailUrl(url)) return {};

    std::string probePath = cachePath + ".probe";
    if (HttpClient::downloadToFile(url, probePath, HttpClient::kMaxThumbnailBytes,
                                   cancelFlag, nullptr, nullptr)) {
        if (!isJpegFile(probePath)) {
            remove(probePath.c_str());
            return {};
        }
        if (rename(probePath.c_str(), cachePath.c_str()) != 0) {
            remove(cachePath.c_str());
            if (rename(probePath.c_str(), cachePath.c_str()) != 0) {
                remove(probePath.c_str());
                return {};
            }
        }
        return cachePath;
    }
    return {};
}

} // namespace ytm

#include "net/ytm_api.hpp"
#include "net/auth.hpp"
#include "net/http.hpp"
#include "storage/sd_library.hpp"

#include <cstdlib>
#include <cstring>
#include <jansson.h>
#include <sys/stat.h>

namespace ytm {

namespace {

constexpr const char* kSearchUrl = "https://music.youtube.com/youtubei/v1/search?prettyPrint=false";
constexpr const char* kBrowseUrl = "https://music.youtube.com/youtubei/v1/browse?prettyPrint=false";
constexpr const char* kPlayerUrl = "https://music.youtube.com/youtubei/v1/player?prettyPrint=false";

std::vector<std::string> buildWebRemixHeaders() {
    std::vector<std::string> headers = {
        "Origin: https://music.youtube.com",
        "Referer: https://music.youtube.com/",
        "X-YouTube-Client-Name: 67",
        "X-YouTube-Client-Version: 1.20241127.01.00"
    };
    auto auth = YtmAuth::buildAuthHeaders();
    headers.insert(headers.end(), auth.begin(), auth.end());
    return headers;
}

std::string buildWebRemixContext() {
    return R"("context":{"client":{"clientName":"WEB_REMIX","clientVersion":"1.20241127.01.00","hl":"en","gl":"US"}})";
}

std::string buildAndroidMusicContext() {
    return R"("context":{"client":{"clientName":"ANDROID_MUSIC","clientVersion":"6.42.52","androidSdkVersion":33,"hl":"en","gl":"US"}})";
}

std::string escapeJsonString(const std::string& input) {
    json_t* s = json_string(input.c_str());
    char* dumped = json_dumps(s, JSON_ENCODE_ANY);
    std::string result = dumped ? dumped : "\"\"";
    if (dumped) free(dumped);
    json_decref(s);
    return result;
}

double parseDurationText(const std::string& text) {
    // Handles "m:ss" or "h:mm:ss"
    int parts[3] = {0, 0, 0};
    int count = 0;
    size_t start = 0;
    while (start < text.size() && count < 3) {
        size_t colon = text.find(':', start);
        std::string token = (colon == std::string::npos)
            ? text.substr(start)
            : text.substr(start, colon - start);
        if (token.empty()) return 0.0;
        for (char c : token) {
            if (c < '0' || c > '9') return 0.0;
        }
        parts[count++] = std::atoi(token.c_str());
        if (colon == std::string::npos) break;
        start = colon + 1;
    }
    if (count == 2) return parts[0] * 60.0 + parts[1];
    if (count == 3) return parts[0] * 3600.0 + parts[1] * 60.0 + parts[2];
    return 0.0;
}

std::string extractRunsText(json_t* obj) {
    if (!obj) return {};
    json_t* runs = json_object_get(obj, "runs");
    if (!json_is_array(runs)) return {};
    std::string out;
    size_t idx = 0;
    json_t* item = nullptr;
    json_array_foreach(runs, idx, item) {
        json_t* txt = json_object_get(item, "text");
        if (json_is_string(txt)) {
            out += json_string_value(txt);
        }
    }
    return out;
}

void collectMusicItems(json_t* node, std::vector<Track>& out, size_t maxItems) {
    if (!node || out.size() >= maxItems) return;

    if (json_is_object(node)) {
        json_t* renderer = json_object_get(node, "musicResponsiveListItemRenderer");
        if (json_is_object(renderer)) {
            std::string videoId;
            // Check playlistItemData.videoId
            json_t* pid = json_object_get(renderer, "playlistItemData");
            if (json_is_object(pid)) {
                json_t* vid = json_object_get(pid, "videoId");
                if (json_is_string(vid)) videoId = json_string_value(vid);
            }
            // Fallback: overlay -> musicItemThumbnailOverlayRenderer -> content -> musicPlayButtonRenderer -> playNavigationEndpoint -> watchEndpoint -> videoId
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

            if (!videoId.empty()) {
                Track tr;
                tr.id = videoId;
                tr.source = TrackSource::YouTubeMusic;
                tr.format = AudioFormat::Opus;

                // Check if already cached on SD
                std::string cachePath = std::string(SdLibrary::kCacheDir) + "/" + SdLibrary::sanitizeFilename(videoId) + ".opus";
                struct stat st {};
                if (stat(cachePath.c_str(), &st) == 0 && st.st_size > 1024) {
                    tr.localPath = cachePath;
                    tr.cached = true;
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
                                } else {
                                    parts.push_back(s);
                                }
                            }
                            if (!parts.empty()) tr.artist = parts[0];
                            if (parts.size() > 1) tr.album = parts[1];
                        }
                    }
                }
                // Extract album art thumbnail URL (with standard YouTube JPEG fallback)
                json_t* thumbObj = json_object_get(renderer, "thumbnail");
                json_t* mtr = thumbObj ? json_object_get(thumbObj, "musicThumbnailRenderer") : nullptr;
                json_t* inner = mtr ? json_object_get(mtr, "thumbnail") : nullptr;
                json_t* thumbs = inner ? json_object_get(inner, "thumbnails") : nullptr;
                if (json_is_array(thumbs) && json_array_size(thumbs) > 0) {
                    json_t* best = json_array_get(thumbs, json_array_size(thumbs) - 1);
                    json_t* u = best ? json_object_get(best, "url") : nullptr;
                    if (json_is_string(u)) tr.thumbnailUrl = json_string_value(u);
                }
                if (tr.thumbnailUrl.empty()) {
                    tr.thumbnailUrl = "https://i.ytimg.com/vi/" + videoId + "/hqdefault.jpg";
                }

                if (tr.artist.empty()) tr.artist = "YouTube Music";
                if (!tr.title.empty()) {
                    out.push_back(std::move(tr));
                }
            }
            return;
        }

        const char* key = nullptr;
        json_t* val = nullptr;
        json_object_foreach(node, key, val) {
            collectMusicItems(val, out, maxItems);
            if (out.size() >= maxItems) return;
        }
    } else if (json_is_array(node)) {
        size_t idx = 0;
        json_t* val = nullptr;
        json_array_foreach(node, idx, val) {
            collectMusicItems(val, out, maxItems);
            if (out.size() >= maxItems) return;
        }
    }
}

void collectPlaylists(json_t* node, std::vector<Playlist>& out, size_t maxItems) {
    if (!node || out.size() >= maxItems) return;

    if (json_is_object(node)) {
        json_t* card = json_object_get(node, "musicTwoRowItemRenderer");
        if (json_is_object(card)) {
            json_t* nav = json_object_get(card, "navigationEndpoint");
            json_t* be = nav ? json_object_get(nav, "browseEndpoint") : nullptr;
            json_t* bid = be ? json_object_get(be, "browseId") : nullptr;
            if (json_is_string(bid)) {
                std::string browseId = json_string_value(bid);
                if (!browseId.empty() && browseId != "VLLM") {
                    Playlist pl;
                    pl.browseId = browseId;
                    pl.title = extractRunsText(json_object_get(card, "title"));
                    pl.subtitle = extractRunsText(json_object_get(card, "subtitle"));
                    if (!pl.title.empty()) {
                        out.push_back(std::move(pl));
                    }
                }
            }
            return;
        }

        const char* key = nullptr;
        json_t* val = nullptr;
        json_object_foreach(node, key, val) {
            collectPlaylists(val, out, maxItems);
            if (out.size() >= maxItems) return;
        }
    } else if (json_is_array(node)) {
        size_t idx = 0;
        json_t* val = nullptr;
        json_array_foreach(node, idx, val) {
            collectPlaylists(val, out, maxItems);
            if (out.size() >= maxItems) return;
        }
    }
}

} // namespace

std::vector<Track> YtmApi::searchSongs(const std::string& query, std::string* outError) {
    std::vector<Track> results;
    if (query.empty()) return results;

    // params "EgWKAQIIAWoKEAkQBRAKEAMQBA%3D%3D" filters to Songs on YouTube Music
    std::string payload = "{" + buildWebRemixContext() +
        ",\"query\":" + escapeJsonString(query) +
        ",\"params\":\"EgWKAQIIAWoKEAkQBRAKEAMQBA%3D%3D\"}";

    HttpResponse resp = HttpClient::postJson(kSearchUrl, payload, buildWebRemixHeaders(), 15);
    if (!resp.ok()) {
        if (outError) *outError = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
        return results;
    }

    json_error_t jerr {};
    json_t* root = json_loads(resp.body.c_str(), 0, &jerr);
    if (!root) {
        if (outError) *outError = "JSON parse error";
        return results;
    }

    collectMusicItems(root, results, 20);
    json_decref(root);
    return results;
}

std::vector<Track> YtmApi::fetchHomeFeed(std::string* outError) {
    std::vector<Track> results;
    const char* browseId = YtmAuth::isSignedIn() ? "FEmusic_home" : "FEmusic_charts";
    std::string payload = "{" + buildWebRemixContext() + ",\"browseId\":\"" + browseId + "\"}";

    HttpResponse resp = HttpClient::postJson(kBrowseUrl, payload, buildWebRemixHeaders(), 15);
    if (!resp.ok()) {
        if (outError) *outError = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
        return results;
    }

    json_error_t jerr {};
    json_t* root = json_loads(resp.body.c_str(), 0, &jerr);
    if (!root) {
        if (outError) *outError = "JSON parse error";
        return results;
    }

    collectMusicItems(root, results, 25);
    json_decref(root);
    return results;
}

std::vector<Playlist> YtmApi::fetchLibraryPlaylists(std::string* outError) {
    std::vector<Playlist> results;
    if (!YtmAuth::isSignedIn()) {
        if (outError) *outError = "Not signed in (missing cookies.txt)";
        return results;
    }

    // Always include Liked Songs at the top
    results.push_back({"VLLM", "Liked Songs", "Your liked YouTube Music tracks"});

    std::string payload = "{" + buildWebRemixContext() + ",\"browseId\":\"FEmusic_liked_playlists\"}";
    HttpResponse resp = HttpClient::postJson(kBrowseUrl, payload, buildWebRemixHeaders(), 15);
    if (!resp.ok()) {
        if (outError) *outError = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
        return results;
    }

    json_error_t jerr {};
    json_t* root = json_loads(resp.body.c_str(), 0, &jerr);
    if (!root) {
        if (outError) *outError = "Library JSON parse error";
        return results;
    }

    collectPlaylists(root, results, 40);
    json_decref(root);
    return results;
}

std::vector<Track> YtmApi::fetchPlaylistTracks(const std::string& browseId, std::string* outError) {
    std::vector<Track> results;
    if (browseId.empty()) return results;

    std::string bid = browseId;
    if (bid.rfind("PL", 0) == 0 || bid.rfind("LM", 0) == 0) {
        bid = "VL" + bid;
    }

    std::string payload = "{" + buildWebRemixContext() + ",\"browseId\":" + escapeJsonString(bid) + "}";
    HttpResponse resp = HttpClient::postJson(kBrowseUrl, payload, buildWebRemixHeaders(), 15);
    if (!resp.ok()) {
        if (outError) *outError = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
        return results;
    }

    json_error_t jerr {};
    json_t* root = json_loads(resp.body.c_str(), 0, &jerr);
    if (!root) {
        if (outError) *outError = "Playlist JSON parse error";
        return results;
    }

    collectMusicItems(root, results, 100);
    json_decref(root);
    return results;
}

bool YtmApi::resolveAudioStream(const std::string& videoId,
                                std::string& outUrl,
                                AudioFormat& outFormat,
                                double& outDurationSec,
                                std::string* outError) {
    std::string payload = "{" + buildAndroidMusicContext() +
        ",\"videoId\":" + escapeJsonString(videoId) +
        ",\"contentCheckOk\":true,\"racyCheckOk\":true}";

    std::vector<std::string> headers = {
        "X-YouTube-Client-Name: 21",
        "X-YouTube-Client-Version: 6.42.52"
    };
    auto auth = YtmAuth::buildAuthHeaders();
    headers.insert(headers.end(), auth.begin(), auth.end());

    HttpResponse resp = HttpClient::postJson(kPlayerUrl, payload, headers, 15);
    if (!resp.ok()) {
        if (outError) *outError = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
        return false;
    }

    json_error_t jerr {};
    json_t* root = json_loads(resp.body.c_str(), 0, &jerr);
    if (!root) {
        if (outError) *outError = "Player JSON parse error";
        return false;
    }

    json_t* details = json_object_get(root, "videoDetails");
    if (json_is_object(details)) {
        json_t* len = json_object_get(details, "lengthSeconds");
        if (json_is_string(len)) {
            outDurationSec = std::atof(json_string_value(len));
        }
    }

    json_t* sd = json_object_get(root, "streamingData");
    json_t* formats = sd ? json_object_get(sd, "adaptiveFormats") : nullptr;
    if (!json_is_array(formats)) {
        json_decref(root);
        if (outError) *outError = "No adaptiveFormats returned";
        return false;
    }

    // Prefer Ogg/Opus or WebM/Opus audio-only streams (itag 251 / 250 / 249)
    std::string bestUrl;
    long bestBitrate = -1;
    AudioFormat bestFmt = AudioFormat::Unknown;

    size_t idx = 0;
    json_t* item = nullptr;
    json_array_foreach(formats, idx, item) {
        json_t* mime = json_object_get(item, "mimeType");
        json_t* url = json_object_get(item, "url");
        if (!json_is_string(mime) || !json_is_string(url)) continue;

        std::string m = json_string_value(mime);
        if (m.find("audio/") == std::string::npos) continue;

        long bitrate = 0;
        json_t* br = json_object_get(item, "bitrate");
        if (json_is_integer(br)) bitrate = static_cast<long>(json_integer_value(br));

        AudioFormat fmt = AudioFormat::Unknown;
        if (m.find("opus") != std::string::npos) {
            fmt = AudioFormat::Opus;
        } else if (m.find("mpeg") != std::string::npos || m.find("mp3") != std::string::npos) {
            fmt = AudioFormat::Mp3;
        }

        // Strongly prefer Opus (native libopusfile on 3DS)
        if (fmt == AudioFormat::Opus || (bestFmt == AudioFormat::Unknown && fmt != AudioFormat::Unknown)) {
            if (fmt == AudioFormat::Opus && bestFmt != AudioFormat::Opus) {
                bestUrl = json_string_value(url);
                bestBitrate = bitrate;
                bestFmt = fmt;
            } else if (fmt == bestFmt && bitrate > bestBitrate) {
                bestUrl = json_string_value(url);
                bestBitrate = bitrate;
            }
        }
    }

    json_decref(root);
    if (bestUrl.empty()) {
        if (outError) *outError = "No playable audio stream found";
        return false;
    }

    outUrl = std::move(bestUrl);
    outFormat = bestFmt;
    return true;
}

bool YtmApi::downloadTrack(Track& track,
                           bool savePermanent,
                           std::atomic<bool>* cancelFlag,
                           std::string* outError) {
    SdLibrary::ensureDirectories();

    std::string url = track.streamUrl;
    AudioFormat fmt = track.format;
    double dur = track.durationSec;

    if (url.empty()) {
        if (!resolveAudioStream(track.id, url, fmt, dur, outError)) {
            return false;
        }
        track.streamUrl = url;
        track.format = fmt;
        if (dur > 0.0) track.durationSec = dur;
    }

    std::string ext = (fmt == AudioFormat::Mp3) ? ".mp3" : ".opus";
    std::string destDir = savePermanent ? SdLibrary::kMusicDir : SdLibrary::kCacheDir;
    std::string filename = savePermanent
        ? SdLibrary::sanitizeFilename(track.artist + " - " + track.title)
        : SdLibrary::sanitizeFilename(track.id);
    std::string destPath = destDir + "/" + filename + ext;

    if (!HttpClient::downloadToFile(url, destPath, cancelFlag, nullptr, outError)) {
        return false;
    }

    track.localPath = destPath;
    track.cached = true;
    return true;
}

std::vector<LyricLine> YtmApi::fetchSyncedLyrics(const Track& track) {
    // 1. Try local SD .lrc cache first
    auto local = SdLibrary::loadLyricsForTrack(track);
    if (!local.empty()) return local;

    if (track.title.empty()) return {};

    // 2. Query LRCLib (same open lyrics ecosystem used by ytm-rs)
    std::string url = "https://lrclib.net/api/get?track_name=" + HttpClient::urlEncode(track.title);
    if (!track.artist.empty() && track.artist != "SD Card" && track.artist != "YouTube Music") {
        url += "&artist_name=" + HttpClient::urlEncode(track.artist);
    }

    HttpResponse resp = HttpClient::get(url, {"Accept: application/json"}, 10);
    if (!resp.ok()) return {};

    json_error_t jerr {};
    json_t* root = json_loads(resp.body.c_str(), 0, &jerr);
    if (!root || !json_is_object(root)) {
        if (root) json_decref(root);
        return {};
    }

    std::string lrc;
    json_t* synced = json_object_get(root, "syncedLyrics");
    if (json_is_string(synced) && json_string_value(synced)[0]) {
        lrc = json_string_value(synced);
    }
    json_decref(root);

    if (lrc.empty()) return {};
    SdLibrary::saveLyricsForTrack(track, lrc);
    return SdLibrary::parseLrcText(lrc);
}

std::string YtmApi::fetchThumbnailToCache(const Track& track) {
    if (track.id.empty()) return {};
    SdLibrary::ensureDirectories();

    std::string cachePath = std::string(SdLibrary::kCacheDir) + "/" +
                            SdLibrary::sanitizeFilename(track.id) + ".jpg";
    struct stat st {};
    if (stat(cachePath.c_str(), &st) == 0 && st.st_size > 256) {
        return cachePath;
    }

    std::string url = track.thumbnailUrl;
    if (url.empty() && track.source == TrackSource::YouTubeMusic) {
        url = "https://i.ytimg.com/vi/" + track.id + "/hqdefault.jpg";
    }
    if (url.empty()) return {};

    if (HttpClient::downloadToFile(url, cachePath, nullptr, nullptr, nullptr)) {
        return cachePath;
    }
    return {};
}

} // namespace ytm

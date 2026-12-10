#include "net/auth.hpp"

#include <3ds.h>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <map>
#include <mbedtls/platform_util.h>
#include <mbedtls/sha1.h>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace ytm {

std::string YtmAuth::s_cookieHeader;
std::string YtmAuth::s_sapisid;
bool YtmAuth::s_signedIn = false;
int YtmAuth::s_authUser = 0;

namespace {

constexpr const char* kOrigin = "https://music.youtube.com";
constexpr size_t kMaxCookieFileBytes = 64 * 1024;
constexpr long long kMinValidUnixTime = 1577836800LL; // 2020-01-01

LightLock g_authLock{};
bool g_authLockInit = false;

void ensureLock() {
    if (!g_authLockInit) {
        LightLock_Init(&g_authLock);
        g_authLockInit = true;
    }
}

void zeroizeString(std::string& s) {
    if (!s.empty()) {
        mbedtls_platform_zeroize(&s[0], s.size());
        s.clear();
    }
}

std::string toLowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    }
    return s;
}

std::string trimAscii(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) ++start;
    size_t end = s.size();
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) --end;
    return s.substr(start, end - start);
}

// RFC 6265 token (cookie-name): visible ASCII excluding separators and whitespace
bool isValidCookieName(const std::string& name) {
    if (name.empty() || name.size() > 128) return false;
    for (unsigned char c : name) {
        if (c <= 0x20 || c >= 0x7F) return false;
        switch (c) {
            case '(': case ')': case '<': case '>': case '@':
            case ',': case ';': case ':': case '\\': case '"':
            case '/': case '[': case ']': case '?': case '=':
            case '{': case '}':
                return false;
            default: break;
        }
    }
    return true;
}

// RFC 6265 cookie-octet: 0x21, 0x23-0x2B, 0x2D-0x3A, 0x3C-0x5B, 0x5D-0x7E
bool isValidCookieValue(const std::string& val) {
    if (val.empty() || val.size() > 4096) return false;
    for (unsigned char c : val) {
        if (c <= 0x20 || c >= 0x7F || c == '"' || c == ',' || c == ';' || c == '\\') {
            return false;
        }
    }
    return true;
}

// Strict anchored domain check: only music.youtube.com or .youtube.com / youtube.com
bool isYouTubeMusicDomain(const std::string& rawDomain) {
    std::string d = toLowerAscii(trimAscii(rawDomain));
    if (!d.empty() && d[0] == '.') d.erase(0, 1);
    return d == "youtube.com" || d == "music.youtube.com";
}

bool isValidPath(const std::string& path) {
    return path.empty() || path == "/" || path.rfind("/youtubei", 0) == 0;
}

void parseRawCookieString(const std::string& raw, std::map<std::string, std::string>& cookies) {
    std::string body = trimAscii(raw);
    if (body.size() > 7 && toLowerAscii(body.substr(0, 7)) == "cookie:") {
        body = trimAscii(body.substr(7));
    }

    size_t start = 0;
    while (start < body.size()) {
        size_t semi = body.find(';', start);
        std::string pair = (semi == std::string::npos) ? body.substr(start) : body.substr(start, semi - start);
        size_t eq = pair.find('=');
        if (eq != std::string::npos) {
            std::string k = trimAscii(pair.substr(0, eq));
            std::string v = trimAscii(pair.substr(eq + 1));
            if (isValidCookieName(k) && isValidCookieValue(v)) {
                cookies[k] = v;
            }
        }
        if (semi == std::string::npos) break;
        start = semi + 1;
    }
}

} // namespace

void YtmAuth::clear() {
    ensureLock();
    LightLock_Lock(&g_authLock);
    zeroizeString(s_cookieHeader);
    zeroizeString(s_sapisid);
    s_signedIn = false;
    LightLock_Unlock(&g_authLock);
}

static bool parseTextToCookies(const std::string& content, std::map<std::string, std::string>& cookies) {
    if (content.empty() || content.size() > kMaxCookieFileBytes) return false;

    std::istringstream iss(content);
    std::string line;
    bool sawNetscapeRows = false;
    std::string rawAccum;
    long long now = static_cast<long long>(time(nullptr));

    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string trimmed = trimAscii(line);
        if (trimmed.empty()) continue;

        if (trimmed[0] == '#' && trimmed.rfind("#HttpOnly_", 0) != 0) {
            continue;
        }

        // Handle "Copy as cURL" (-H 'cookie: ...' or -b '...') and "Copy as fetch" ("cookie": "...")
        std::string lower = toLowerAscii(trimmed);
        size_t cookieKey = lower.find("cookie:");
        if (cookieKey != std::string::npos && trimmed.find('\t') == std::string::npos) {
            std::string extracted = trimAscii(trimmed.substr(cookieKey + 7));
            // Strip trailing quote/backslash/comma from cURL or JS fetch lines
            while (!extracted.empty() && (extracted.back() == '\\' || extracted.back() == ',' ||
                                          extracted.back() == '\'' || extracted.back() == '"')) {
                extracted.pop_back();
            }
            parseRawCookieString(extracted, cookies);
            continue;
        }
        size_t fetchKey = lower.find("\"cookie\"");
        if (fetchKey != std::string::npos) {
            size_t colon = trimmed.find(':', fetchKey + 8);
            if (colon != std::string::npos) {
                std::string extracted = trimAscii(trimmed.substr(colon + 1));
                if (!extracted.empty() && extracted.front() == '"') extracted.erase(0, 1);
                while (!extracted.empty() && (extracted.back() == ',' || extracted.back() == '"')) {
                    extracted.pop_back();
                }
                parseRawCookieString(extracted, cookies);
                continue;
            }
        }
        if (lower.rfind("-b ", 0) == 0 || lower.rfind("--cookie ", 0) == 0) {
            size_t sp = trimmed.find(' ');
            std::string extracted = trimAscii(trimmed.substr(sp + 1));
            if (!extracted.empty() && (extracted.front() == '\'' || extracted.front() == '"')) {
                extracted.erase(0, 1);
            }
            while (!extracted.empty() && (extracted.back() == '\\' || extracted.back() == '\'' || extracted.back() == '"')) {
                extracted.pop_back();
            }
            parseRawCookieString(extracted, cookies);
            continue;
        }

        if (line.find('\t') != std::string::npos) {
            std::vector<std::string> fields;
            std::istringstream lss(line);
            std::string tok;
            while (std::getline(lss, tok, '\t')) {
                fields.push_back(tok);
            }
            if (fields.size() >= 7) {
                sawNetscapeRows = true;
                std::string domain = trimAscii(fields[0]);
                if (domain.rfind("#HttpOnly_", 0) == 0) {
                    domain = domain.substr(10);
                }
                std::string path = trimAscii(fields[2]);
                long long expiry = std::strtoll(fields[4].c_str(), nullptr, 10);
                if (expiry > 0 && now >= kMinValidUnixTime && expiry < now) {
                    continue; // Skip expired cookie
                }
                if (isYouTubeMusicDomain(domain) && isValidPath(path)) {
                    std::string name = trimAscii(fields[5]);
                    std::string val = trimAscii(fields[6]);
                    if (isValidCookieName(name) && isValidCookieValue(val)) {
                        cookies[name] = val;
                    }
                }
                continue;
            }
        }

        if (!rawAccum.empty()) rawAccum += "; ";
        rawAccum += trimmed;
    }
    zeroizeString(line);

    if (!sawNetscapeRows && cookies.empty() && !rawAccum.empty()) {
        parseRawCookieString(rawAccum, cookies);
    }
    zeroizeString(rawAccum);
    return !cookies.empty();
}

namespace {
bool isYouTubeAuthCookie(const std::string& name);
}

bool YtmAuth::commitCookies(void* cookieMapPtr) {
    auto& cookies = *static_cast<std::map<std::string, std::string>*>(cookieMapPtr);
    if (cookies.empty()) return false;

    auto it = cookies.find("SAPISID");
    if (it == cookies.end()) it = cookies.find("__Secure-3PAPISID");
    if (it == cookies.end() || !isValidCookieValue(it->second)) {
        for (auto& kv : cookies) zeroizeString(kv.second);
        return false;
    }

    std::string sapisid = it->second;
    std::string header;
    for (auto& kv : cookies) {
        if (isYouTubeAuthCookie(kv.first)) {
            if (!header.empty()) header += "; ";
            header += kv.first + "=" + kv.second;
        }
        zeroizeString(kv.second);
    }

    ensureLock();
    LightLock_Lock(&g_authLock);
    s_sapisid = std::move(sapisid);
    s_cookieHeader = std::move(header);
    s_signedIn = true;
    LightLock_Unlock(&g_authLock);
    return true;
}

bool YtmAuth::loadFromSd() {
    clear();

    struct stat st {};
    if (stat(kCookiePath, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        static_cast<size_t>(st.st_size) > kMaxCookieFileBytes) {
        return false;
    }

    std::ifstream ifs(kCookiePath, std::ios::binary);
    if (!ifs.good()) return false;
    std::string content(static_cast<size_t>(st.st_size), '\0');
    ifs.read(&content[0], st.st_size);
    content.resize(static_cast<size_t>(ifs.gcount()));

    std::map<std::string, std::string> cookies;
    bool parsed = parseTextToCookies(content, cookies);
    zeroizeString(content);
    if (!parsed) return false;
    return commitCookies(&cookies);
}

namespace {

bool isYouTubeAuthCookie(const std::string& name) {
    static constexpr const char* kAllowed[] = {
        "SAPISID", "__Secure-3PAPISID", "__Secure-1PAPISID",
        "SID", "__Secure-3PSID", "__Secure-1PSID",
        "HSID", "SSID", "APISID",
        "LOGIN_INFO", "SIDCC", "__Secure-1PSIDCC", "__Secure-3PSIDCC",
        "SOCS", "CONSENT", "YSC", "VISITOR_INFO1_LIVE", "VISITOR_PRIVACY_METADATA",
        "PREF", "__Secure-1PSIDTS", "__Secure-3PSIDTS"
    };
    for (const char* a : kAllowed) {
        if (name == a) return true;
    }
    return false;
}

void secureDeleteFile(const char* path) {
    struct stat st {};
    if (stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
        FILE* fp = fopen(path, "r+b");
        if (fp) {
            char zeros[512]{};
            size_t rem = static_cast<size_t>(st.st_size);
            while (rem > 0) {
                size_t chunk = (rem > sizeof(zeros)) ? sizeof(zeros) : rem;
                if (fwrite(zeros, 1, chunk, fp) != chunk) break;
                rem -= chunk;
            }
            bool flushOk = (fflush(fp) == 0);
            bool syncOk = flushOk && (fsync(fileno(fp)) == 0);
            bool closeOk = (fclose(fp) == 0);
            if (!syncOk || !closeOk) {
                // Overwrite not verified: truncate so no secret bytes remain
                // addressable before unlinking.
                FILE* tfp = fopen(path, "wb");
                if (tfp) {
                    fflush(tfp);
                    fsync(fileno(tfp));
                    fclose(tfp);
                }
            }
        }
    }
    remove(path);
}

} // namespace

bool YtmAuth::saveAndLoadRaw(const std::string& rawInput, std::string* outError) {
    if (rawInput.empty() || rawInput.size() > kMaxCookieFileBytes) {
        if (outError) *outError = "Cookie input is empty or too large (max 64 KB)";
        return false;
    }

    std::map<std::string, std::string> rawCookies;
    if (!parseTextToCookies(rawInput, rawCookies)) {
        if (outError) *outError = "No valid cookies found. Paste a Cookie header, Copy as cURL, or cookies.txt.";
        return false;
    }

    // Q6: Persist only YouTube auth cookies; drop unrelated site/tracking cookies
    std::map<std::string, std::string> cookies;
    for (auto& kv : rawCookies) {
        if (isYouTubeAuthCookie(kv.first)) {
            cookies[kv.first] = std::move(kv.second);
        } else {
            zeroizeString(kv.second);
        }
    }
    rawCookies.clear();

    auto it = cookies.find("SAPISID");
    if (it == cookies.end()) it = cookies.find("__Secure-3PAPISID");
    if (it == cookies.end() || !isValidCookieValue(it->second)) {
        for (auto& kv : cookies) zeroizeString(kv.second);
        if (outError) *outError = "Missing SAPISID / __Secure-3PAPISID. Make sure you are signed in to music.youtube.com.";
        return false;
    }

    // Build normalized Cookie header to persist cleanly to SD card
    std::string normalized = "Cookie: ";
    bool first = true;
    for (const auto& kv : cookies) {
        if (!first) normalized += "; ";
        normalized += kv.first + "=" + kv.second;
        first = false;
    }
    normalized += "\n";

    std::string tmpPath = std::string(kCookiePath) + ".tmp";
    FILE* fp = fopen(tmpPath.c_str(), "wb");
    if (!fp) {
        zeroizeString(normalized);
        for (auto& kv : cookies) zeroizeString(kv.second);
        if (outError) *outError = "Could not write cookies.txt to SD card";
        return false;
    }
    size_t expectedBytes = normalized.size();
    size_t wrote = fwrite(normalized.data(), 1, normalized.size(), fp);
    bool flushOk = (fflush(fp) == 0 && fsync(fileno(fp)) == 0);
    bool closeOk = (fclose(fp) == 0);
    zeroizeString(normalized);

    if (wrote != expectedBytes || !flushOk || !closeOk) {
        secureDeleteFile(tmpPath.c_str());
        for (auto& kv : cookies) zeroizeString(kv.second);
        if (outError) *outError = "Failed writing cookies.txt to SD card";
        return false;
    }
    secureDeleteFile(kCookiePath);
    if (rename(tmpPath.c_str(), kCookiePath) != 0) {
        secureDeleteFile(tmpPath.c_str());
        for (auto& kv : cookies) zeroizeString(kv.second);
        if (outError) *outError = "Failed saving cookies.txt to SD card";
        return false;
    }

    clear();
    return commitCookies(&cookies);
}

void YtmAuth::signOut() {
    clear();
    secureDeleteFile(kCookiePath);
    std::string tmpPath = std::string(kCookiePath) + ".tmp";
    secureDeleteFile(tmpPath.c_str());
}

bool YtmAuth::isSignedIn() {
    ensureLock();
    LightLock_Lock(&g_authLock);
    bool res = s_signedIn;
    LightLock_Unlock(&g_authLock);
    return res;
}

std::string YtmAuth::statusSummary() {
    return isSignedIn() ? "Signed In (SD cookies.txt)" : "Guest (no cookies.txt)";
}

void YtmAuth::setAuthUser(int index) {
    ensureLock();
    LightLock_Lock(&g_authLock);
    s_authUser = ((index % 4) + 4) % 4;
    LightLock_Unlock(&g_authLock);
}

int YtmAuth::authUser() {
    ensureLock();
    LightLock_Lock(&g_authLock);
    int res = s_authUser;
    LightLock_Unlock(&g_authLock);
    return res;
}

std::string YtmAuth::computeSapisidHash(const std::string& sapisid, long long timestamp) {
    std::string input = std::to_string(timestamp) + " " + sapisid + " " + kOrigin;
    unsigned char digest[20]{};
    int rc = mbedtls_sha1_ret(reinterpret_cast<const unsigned char*>(input.data()), input.size(), digest);
    zeroizeString(input);
    if (rc != 0) {
        mbedtls_platform_zeroize(digest, sizeof(digest));
        return {};
    }

    char hex[41]{};
    for (int i = 0; i < 20; ++i) {
        snprintf(hex + i * 2, 3, "%02x", digest[i]);
    }
    mbedtls_platform_zeroize(digest, sizeof(digest));
    return std::to_string(timestamp) + "_" + std::string(hex);
}

std::vector<std::string> YtmAuth::buildAuthHeaders() {
    ensureLock();
    LightLock_Lock(&g_authLock);
    if (!s_signedIn || s_sapisid.empty() || s_cookieHeader.empty()) {
        LightLock_Unlock(&g_authLock);
        return {};
    }
    std::string sapisid = s_sapisid;
    std::string cookie = s_cookieHeader;
    int authUserIdx = s_authUser;
    LightLock_Unlock(&g_authLock);

    time_t rawNow = time(nullptr);
    long long ts = static_cast<long long>(rawNow);
    if (rawNow == static_cast<time_t>(-1) || ts < kMinValidUnixTime) {
        zeroizeString(sapisid);
        zeroizeString(cookie);
        return {};
    }

    std::string hash = computeSapisidHash(sapisid, ts);
    zeroizeString(sapisid);
    if (hash.empty()) {
        zeroizeString(cookie);
        return {};
    }

    std::vector<std::string> out = {
        "Cookie: " + cookie,
        "Authorization: SAPISIDHASH " + hash,
        std::string("X-Origin: ") + kOrigin,
        "X-Goog-AuthUser: " + std::to_string(authUserIdx)
    };
    zeroizeString(cookie);
    return out;
}

} // namespace ytm

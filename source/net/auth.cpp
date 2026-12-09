#include "net/auth.hpp"

#include <cctype>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <map>
#include <mbedtls/platform_util.h>
#include <mbedtls/sha1.h>
#include <sstream>
#include <sys/stat.h>

namespace ytm {

std::string YtmAuth::s_cookieHeader;
std::string YtmAuth::s_sapisid;
bool YtmAuth::s_signedIn = false;

namespace {

constexpr const char* kOrigin = "https://music.youtube.com";
constexpr size_t kMaxCookieFileBytes = 64 * 1024; // 64 KB safety limit

std::string trimAndStripCtl(const std::string& s) {
    std::string clean;
    clean.reserve(s.size());
    for (unsigned char c : s) {
        // Strip control characters (CR/LF/NUL) to prevent HTTP header injection
        if (c >= 0x20 && c != 0x7F) {
            clean.push_back(static_cast<char>(c));
        }
    }
    size_t start = 0;
    while (start < clean.size() && std::isspace(static_cast<unsigned char>(clean[start]))) ++start;
    size_t end = clean.size();
    while (end > start && std::isspace(static_cast<unsigned char>(clean[end - 1]))) --end;
    return clean.substr(start, end - start);
}

bool isYouTubeDomain(const std::string& domain) {
    return domain.find("youtube.com") != std::string::npos ||
           domain.find("google.com") != std::string::npos;
}

void parseRawCookieString(const std::string& raw, std::map<std::string, std::string>& cookies) {
    std::string body = raw;
    if (body.size() > 7) {
        std::string prefix = body.substr(0, 7);
        for (char& c : prefix) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (prefix == "cookie:") {
            body = trimAndStripCtl(body.substr(7));
        }
    }

    size_t start = 0;
    while (start < body.size()) {
        size_t semi = body.find(';', start);
        std::string pair = (semi == std::string::npos) ? body.substr(start) : body.substr(start, semi - start);
        size_t eq = pair.find('=');
        if (eq != std::string::npos) {
            std::string k = trimAndStripCtl(pair.substr(0, eq));
            std::string v = trimAndStripCtl(pair.substr(eq + 1));
            if (!k.empty() && !v.empty()) {
                cookies[k] = v;
            }
        }
        if (semi == std::string::npos) break;
        start = semi + 1;
    }
}

} // namespace

void YtmAuth::clear() {
    if (!s_cookieHeader.empty()) {
        mbedtls_platform_zeroize(&s_cookieHeader[0], s_cookieHeader.size());
        s_cookieHeader.clear();
    }
    if (!s_sapisid.empty()) {
        mbedtls_platform_zeroize(&s_sapisid[0], s_sapisid.size());
        s_sapisid.clear();
    }
    s_signedIn = false;
}

bool YtmAuth::loadFromSd() {
    clear();

    struct stat st {};
    if (stat(kCookiePath, &st) != 0 || st.st_size <= 0 ||
        static_cast<size_t>(st.st_size) > kMaxCookieFileBytes) {
        return false;
    }

    std::ifstream ifs(kCookiePath);
    if (!ifs.good()) {
        return false;
    }

    std::map<std::string, std::string> cookies;
    std::string line;
    bool sawNetscapeRows = false;
    std::string rawAccum;

    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string trimmed = trimAndStripCtl(line);
        if (trimmed.empty()) continue;

        if (trimmed[0] == '#' && trimmed.rfind("#HttpOnly_", 0) != 0) {
            continue;
        }

        if (line.find('\t') != std::string::npos) {
            std::vector<std::string> fields;
            std::istringstream iss(line);
            std::string tok;
            while (std::getline(iss, tok, '\t')) {
                fields.push_back(tok);
            }
            if (fields.size() >= 7) {
                sawNetscapeRows = true;
                std::string domain = trimAndStripCtl(fields[0]);
                if (domain.rfind("#HttpOnly_", 0) == 0) {
                    domain = domain.substr(10);
                }
                if (isYouTubeDomain(domain)) {
                    std::string name = trimAndStripCtl(fields[5]);
                    std::string val = trimAndStripCtl(fields[6]);
                    if (!name.empty() && !val.empty()) {
                        cookies[name] = val;
                    }
                }
                continue;
            }
        }

        // Otherwise treat as raw Cookie header text
        if (!rawAccum.empty()) rawAccum += "; ";
        rawAccum += trimmed;
    }

    if (!sawNetscapeRows && !rawAccum.empty()) {
        parseRawCookieString(rawAccum, cookies);
    }

    if (cookies.empty()) {
        return false;
    }

    // Look for SAPISID (or __Secure-3PAPISID fallback)
    auto it = cookies.find("SAPISID");
    if (it == cookies.end()) {
        it = cookies.find("__Secure-3PAPISID");
    }
    if (it == cookies.end() || it->second.empty()) {
        return false;
    }
    s_sapisid = it->second;

    // Assemble Cookie header
    std::string header;
    for (const auto& kv : cookies) {
        if (!header.empty()) header += "; ";
        header += kv.first + "=" + kv.second;
    }
    s_cookieHeader = std::move(header);
    s_signedIn = true;
    return true;
}

bool YtmAuth::isSignedIn() {
    return s_signedIn;
}

std::string YtmAuth::statusSummary() {
    if (s_signedIn) {
        return "Signed In (SD cookies.txt)";
    }
    return "Guest (no cookies.txt)";
}

std::string YtmAuth::computeSapisidHash(const std::string& sapisid, long long timestamp) {
    std::string input = std::to_string(timestamp) + " " + sapisid + " " + kOrigin;
    unsigned char digest[20]{};
    mbedtls_sha1_ret(reinterpret_cast<const unsigned char*>(input.data()), input.size(), digest);

    char hex[41]{};
    for (int i = 0; i < 20; ++i) {
        snprintf(hex + i * 2, 3, "%02x", digest[i]);
    }
    return std::to_string(timestamp) + "_" + std::string(hex);
}

std::vector<std::string> YtmAuth::buildAuthHeaders() {
    if (!s_signedIn || s_sapisid.empty() || s_cookieHeader.empty()) {
        return {};
    }
    long long ts = static_cast<long long>(time(nullptr));
    std::string hash = computeSapisidHash(s_sapisid, ts);
    return {
        "Cookie: " + s_cookieHeader,
        "Authorization: SAPISIDHASH " + hash,
        std::string("X-Origin: ") + kOrigin,
        "X-Goog-AuthUser: 0"
    };
}

} // namespace ytm

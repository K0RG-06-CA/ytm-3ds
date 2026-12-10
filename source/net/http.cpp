#include "net/http.hpp"

#include <3ds.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <curl/curl.h>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>

namespace ytm {

namespace {

constexpr const char* kUserAgent       = "com.google.android.apps.youtube.music/6.42.52 (Linux; U; Android 13) gzip";
constexpr const char* kBundledCaPath   = "romfs:/certs/cacert.pem";
constexpr size_t      kMaxApiBodyBytes = 4 * 1024 * 1024; // 4 MB safety cap for JSON API responses

LightLock g_curlLock{};
CURL* g_sharedCurl = nullptr;
std::atomic<bool> g_initialized{false};
std::atomic<uint32_t> g_tmpSeq{0};

const char* resolveCaBundlePath() {
    // Strictly use read-only bundled Root CAs from romfs (never silently trust world-writable SD card files)
    struct stat st {};
    if (stat(kBundledCaPath, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
        return kBundledCaPath;
    }
    return nullptr;
}

bool isSafeHeader(const std::string& h) {
    for (unsigned char c : h) {
        if (c == '\r' || c == '\n' || c == '\0') return false;
    }
    return !h.empty();
}

size_t writeToStringCallback(void* contents, size_t size, size_t nmemb, void* userp) {
    auto* out = static_cast<std::string*>(userp);
    if (size == 0 || nmemb == 0) return 0;
    if (out->size() >= kMaxApiBodyBytes) return 0;
    if (nmemb > (kMaxApiBodyBytes - out->size()) / size) {
        return 0; // Overflow-safe cap
    }
    size_t total = size * nmemb;
    out->append(static_cast<const char*>(contents), total);
    return total;
}

struct FileDownloadCtx {
    FILE* fp = nullptr;
    size_t maxBytes = 0;
    std::atomic<bool>* cancelFlag = nullptr;
    std::function<void(size_t, size_t)> onProgress;
    size_t downloaded = 0;
    bool overflowed = false;
    bool ioError = false;
};

size_t writeToFileCallback(void* contents, size_t size, size_t nmemb, void* userp) {
    auto* ctx = static_cast<FileDownloadCtx*>(userp);
    if (ctx->cancelFlag && ctx->cancelFlag->load()) return 0;
    if (size == 0 || nmemb == 0) return 0;
    if (ctx->downloaded >= ctx->maxBytes || nmemb > (ctx->maxBytes - ctx->downloaded) / size) {
        ctx->overflowed = true;
        return 0;
    }
    size_t total = size * nmemb;
    size_t written = fwrite(contents, 1, total, ctx->fp);
    if (written != total) {
        ctx->ioError = true;
        return 0;
    }
    ctx->downloaded += written;
    return written;
}

int progressCallback(void* clientp, curl_off_t dltotal, curl_off_t dlnow, curl_off_t, curl_off_t) {
    auto* ctx = static_cast<FileDownloadCtx*>(clientp);
    if (ctx->cancelFlag && ctx->cancelFlag->load()) return 1;
    if (ctx->onProgress) {
        constexpr curl_off_t kMaxSize = static_cast<curl_off_t>(std::numeric_limits<size_t>::max());
        size_t now = (dlnow > 0) ? static_cast<size_t>(std::min(dlnow, kMaxSize)) : 0;
        size_t tot = (dltotal > 0) ? static_cast<size_t>(std::min(dltotal, kMaxSize)) : 0;
        ctx->onProgress(now, tot);
    }
    return 0;
}

bool applySecurityAndCommonOptions(CURL* curl, long timeoutSec, bool allowRedirects,
                                   bool enableCompression, std::string* outErr = nullptr,
                                   bool allowPlainHttp = false) {
    const char* caPath = resolveCaBundlePath();
    if (!caPath) {
        if (outErr) *outErr = "Missing TLS CA bundle (romfs:/certs/cacert.pem)";
        return false;
    }

    auto setOpt = [&](CURLoption opt, auto val) -> bool {
        if (curl_easy_setopt(curl, opt, val) != CURLE_OK) {
            if (outErr) *outErr = "Failed to configure TLS/HTTP option";
            return false;
        }
        return true;
    };

    if (!setOpt(CURLOPT_USERAGENT, kUserAgent)) return false;
    if (!setOpt(CURLOPT_FOLLOWLOCATION, allowRedirects ? 1L : 0L)) return false;
    if (!setOpt(CURLOPT_MAXREDIRS, allowRedirects ? 5L : 0L)) return false;
    if (!setOpt(CURLOPT_UNRESTRICTED_AUTH, 0L)) return false;
    if (!setOpt(CURLOPT_CONNECTTIMEOUT, 10L)) return false;
    if (!setOpt(CURLOPT_TIMEOUT, timeoutSec)) return false;
    if (!setOpt(CURLOPT_LOW_SPEED_LIMIT, 1024L)) return false;
    if (!setOpt(CURLOPT_LOW_SPEED_TIME, 15L)) return false;
    if (!setOpt(CURLOPT_NOSIGNAL, 1L)) return false;
    if (!setOpt(CURLOPT_TCP_KEEPALIVE, 1L)) return false;

    // Disable transparent decompression for binary media downloads (prevents gzip bombs)
    if (enableCompression) {
        if (!setOpt(CURLOPT_ACCEPT_ENCODING, "")) return false;
    } else {
        if (!setOpt(CURLOPT_ACCEPT_ENCODING, static_cast<const char*>(nullptr))) return false;
    }

    // Strict HTTPS-only by default (allowPlainHttp is only used for user-configured LAN proxy IPs)
    if (!setOpt(CURLOPT_PROTOCOLS_STR, allowPlainHttp ? "http,https" : "https")) return false;
    if (!setOpt(CURLOPT_REDIR_PROTOCOLS_STR, "https")) return false;
    if (!setOpt(CURLOPT_SSLVERSION, CURL_SSLVERSION_TLSv1_2)) return false;
    if (!setOpt(CURLOPT_CAPATH, static_cast<const char*>(nullptr))) return false;
    if (!setOpt(CURLOPT_CAINFO, caPath)) return false;
    if (!setOpt(CURLOPT_SSL_VERIFYPEER, 1L)) return false;
    if (!setOpt(CURLOPT_SSL_VERIFYHOST, 2L)) return false;
    return true;
}

int cancelXferCallback(void* clientp, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    auto* flag = static_cast<std::atomic<bool>*>(clientp);
    return (flag && flag->load()) ? 1 : 0;
}

bool appendSafeHeaders(struct curl_slist*& list, const std::vector<std::string>& headers, std::string& err) {
    for (const auto& h : headers) {
        if (!isSafeHeader(h)) {
            err = "Invalid HTTP header rejected";
            return false;
        }
        struct curl_slist* next = curl_slist_append(list, h.c_str());
        if (!next) {
            err = "Out of memory building HTTP headers";
            return false;
        }
        list = next;
    }
    return true;
}

} // namespace

bool HttpClient::init() {
    if (g_initialized.load()) return true;
    LightLock_Init(&g_curlLock);
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        return false;
    }
    g_sharedCurl = curl_easy_init();
    g_initialized.store(true);
    return true;
}

void HttpClient::shutdown() {
    if (!g_initialized.exchange(false)) return;
    LightLock_Lock(&g_curlLock);
    if (g_sharedCurl) {
        curl_easy_cleanup(g_sharedCurl);
        g_sharedCurl = nullptr;
    }
    LightLock_Unlock(&g_curlLock);
    curl_global_cleanup();
}

HttpResponse HttpClient::get(const std::string& url,
                             const std::vector<std::string>& headers,
                             long timeoutSec,
                             std::atomic<bool>* cancelFlag,
                             bool allowPlainHttp) {
    HttpResponse resp;
    if (!g_initialized.load()) {
        resp.error = "HttpClient not initialized";
        return resp;
    }

    LightLock_Lock(&g_curlLock);
    if (!g_initialized.load()) {
        LightLock_Unlock(&g_curlLock);
        resp.error = "HttpClient shut down";
        return resp;
    }

    if (!g_sharedCurl) g_sharedCurl = curl_easy_init();
    CURL* curl = g_sharedCurl;
    if (!curl) {
        LightLock_Unlock(&g_curlLock);
        resp.error = "curl_easy_init failed";
        return resp;
    }

    curl_easy_reset(curl);
    // Disable redirects on API calls to prevent cross-origin header leakage
    if (!applySecurityAndCommonOptions(curl, timeoutSec, false, true, &resp.error, allowPlainHttp)) {
        LightLock_Unlock(&g_curlLock);
        return resp;
    }

    struct curl_slist* headerList = nullptr;
    if (!appendSafeHeaders(headerList, headers, resp.error)) {
        if (headerList) curl_slist_free_all(headerList);
        LightLock_Unlock(&g_curlLock);
        return resp;
    }

    bool setupOk = curl_easy_setopt(curl, CURLOPT_URL, url.c_str()) == CURLE_OK &&
                   curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeToStringCallback) == CURLE_OK &&
                   curl_easy_setopt(curl, CURLOPT_WRITEDATA, &resp.body) == CURLE_OK;
    if (setupOk && cancelFlag) {
        setupOk = curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, cancelXferCallback) == CURLE_OK &&
                  curl_easy_setopt(curl, CURLOPT_XFERINFODATA, cancelFlag) == CURLE_OK &&
                  curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L) == CURLE_OK;
    }
    if (setupOk && headerList) {
        setupOk = curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headerList) == CURLE_OK;
    }
    if (!setupOk) {
        resp.error = "Failed to configure HTTP request";
        if (headerList) curl_slist_free_all(headerList);
        LightLock_Unlock(&g_curlLock);
        return resp;
    }

    CURLcode res = curl_easy_perform(curl);
    if (res != CURLE_OK) {
        resp.error = curl_easy_strerror(res);
    } else {
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &resp.statusCode);
    }

    if (headerList) curl_slist_free_all(headerList);
    LightLock_Unlock(&g_curlLock);
    return resp;
}

HttpResponse HttpClient::postJson(const std::string& url,
                                  const std::string& jsonBody,
                                  const std::vector<std::string>& headers,
                                  long timeoutSec,
                                  std::atomic<bool>* cancelFlag) {
    HttpResponse resp;
    if (!g_initialized.load()) {
        resp.error = "HttpClient not initialized";
        return resp;
    }

    LightLock_Lock(&g_curlLock);
    if (!g_initialized.load()) {
        LightLock_Unlock(&g_curlLock);
        resp.error = "HttpClient shut down";
        return resp;
    }

    if (!g_sharedCurl) g_sharedCurl = curl_easy_init();
    CURL* curl = g_sharedCurl;
    if (!curl) {
        LightLock_Unlock(&g_curlLock);
        resp.error = "curl_easy_init failed";
        return resp;
    }

    curl_easy_reset(curl);
    // Strictly disable redirects on authenticated POST requests
    if (!applySecurityAndCommonOptions(curl, timeoutSec, false, true, &resp.error)) {
        LightLock_Unlock(&g_curlLock);
        return resp;
    }

    struct curl_slist* headerList = curl_slist_append(nullptr, "Content-Type: application/json");
    if (!headerList || !appendSafeHeaders(headerList, headers, resp.error)) {
        if (headerList) curl_slist_free_all(headerList);
        if (resp.error.empty()) resp.error = "Out of memory building HTTP headers";
        LightLock_Unlock(&g_curlLock);
        return resp;
    }

    bool setupOk = curl_easy_setopt(curl, CURLOPT_URL, url.c_str()) == CURLE_OK &&
                   curl_easy_setopt(curl, CURLOPT_POST, 1L) == CURLE_OK &&
                   curl_easy_setopt(curl, CURLOPT_POSTFIELDS, jsonBody.c_str()) == CURLE_OK &&
                   curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(jsonBody.size())) == CURLE_OK &&
                   curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headerList) == CURLE_OK &&
                   curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeToStringCallback) == CURLE_OK &&
                   curl_easy_setopt(curl, CURLOPT_WRITEDATA, &resp.body) == CURLE_OK;
    if (setupOk && cancelFlag) {
        setupOk = curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, cancelXferCallback) == CURLE_OK &&
                  curl_easy_setopt(curl, CURLOPT_XFERINFODATA, cancelFlag) == CURLE_OK &&
                  curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L) == CURLE_OK;
    }
    if (!setupOk) {
        resp.error = "Failed to configure HTTP request";
        curl_slist_free_all(headerList);
        LightLock_Unlock(&g_curlLock);
        return resp;
    }

    CURLcode res = curl_easy_perform(curl);
    if (res != CURLE_OK) {
        resp.error = curl_easy_strerror(res);
    } else {
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &resp.statusCode);
    }

    curl_slist_free_all(headerList);
    LightLock_Unlock(&g_curlLock);
    return resp;
}

bool HttpClient::downloadToFile(const std::string& url,
                                const std::string& destPath,
                                size_t maxBytes,
                                std::atomic<bool>* cancelFlag,
                                std::function<void(size_t, size_t)> onProgress,
                                std::string* outError,
                                const char* userAgent,
                                const std::vector<std::string>& extraHeaders,
                                bool allowPlainHttp) {
    if (!g_initialized.load()) {
        if (outError) *outError = "HttpClient not initialized";
        return false;
    }

    // Unique temp path per attempt to avoid collisions
    uint32_t seq = g_tmpSeq.fetch_add(1);
    std::string tmpPath = destPath + ".tmp." + std::to_string(seq);
    FILE* fp = fopen(tmpPath.c_str(), "wb");
    if (!fp) {
        if (outError) *outError = "Cannot open destination file";
        return false;
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        fclose(fp);
        remove(tmpPath.c_str());
        if (outError) *outError = "curl_easy_init failed";
        return false;
    }

    // Q7/M11: Disable redirects on media downloads to prevent redirect-host allowlist bypass
    if (!applySecurityAndCommonOptions(curl, 120, false, false, outError, allowPlainHttp)) {
        fclose(fp);
        remove(tmpPath.c_str());
        curl_easy_cleanup(curl);
        return false;
    }

    struct curl_slist* headerList = nullptr;
    if (!extraHeaders.empty()) {
        std::string hdrErr;
        if (!appendSafeHeaders(headerList, extraHeaders, hdrErr)) {
            if (headerList) curl_slist_free_all(headerList);
            fclose(fp);
            remove(tmpPath.c_str());
            curl_easy_cleanup(curl);
            if (outError) *outError = hdrErr;
            return false;
        }
        if (curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headerList) != CURLE_OK) {
            curl_slist_free_all(headerList);
            fclose(fp);
            remove(tmpPath.c_str());
            curl_easy_cleanup(curl);
            if (outError) *outError = "Failed to configure HTTP request";
            return false;
        }
    }

    if (userAgent && userAgent[0] != '\0') {
        if (curl_easy_setopt(curl, CURLOPT_USERAGENT, userAgent) != CURLE_OK) {
            if (headerList) curl_slist_free_all(headerList);
            fclose(fp);
            remove(tmpPath.c_str());
            curl_easy_cleanup(curl);
            if (outError) *outError = "Failed to configure HTTP request";
            return false;
        }
    }

    FileDownloadCtx ctx;
    ctx.fp = fp;
    ctx.maxBytes = (maxBytes > 0) ? maxBytes : kDefaultMaxDownloadBytes;
    ctx.cancelFlag = cancelFlag;
    ctx.onProgress = std::move(onProgress);

    bool setupOk = curl_easy_setopt(curl, CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(ctx.maxBytes)) == CURLE_OK &&
                   curl_easy_setopt(curl, CURLOPT_URL, url.c_str()) == CURLE_OK &&
                   curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeToFileCallback) == CURLE_OK &&
                   curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx) == CURLE_OK &&
                   curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progressCallback) == CURLE_OK &&
                   curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &ctx) == CURLE_OK &&
                   curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L) == CURLE_OK;
    if (!setupOk) {
        fclose(fp);
        remove(tmpPath.c_str());
        if (headerList) curl_slist_free_all(headerList);
        curl_easy_cleanup(curl);
        if (outError) *outError = "Failed to configure HTTP request";
        return false;
    }

    CURLcode res = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);

    bool flushOk = (fflush(fp) == 0 && fsync(fileno(fp)) == 0 && ferror(fp) == 0);
    bool closeOk = (fclose(fp) == 0);
    if (headerList) curl_slist_free_all(headerList);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK || status < 200 || status >= 300 || ctx.downloaded == 0 ||
        ctx.overflowed || ctx.ioError || !flushOk || !closeOk) {
        remove(tmpPath.c_str());
        if (outError) {
            if (ctx.overflowed) *outError = "Download exceeded size limit";
            else if (ctx.ioError || !flushOk || !closeOk) *outError = "SD card write error";
            else if (res != CURLE_OK) *outError = curl_easy_strerror(res);
            else if (status < 200 || status >= 300) *outError = "HTTP " + std::to_string(status);
            else *outError = "Empty response body";
        }
        return false;
    }

    // Backup-swap replace so existing valid file is preserved if rename fails
    std::string bakPath = destPath + ".bak." + std::to_string(seq);
    struct stat st {};
    bool hadExisting = (stat(destPath.c_str(), &st) == 0);
    if (hadExisting && rename(destPath.c_str(), bakPath.c_str()) != 0) {
        remove(bakPath.c_str()); // clear any stale partial backup, keep dest intact
        if (rename(destPath.c_str(), bakPath.c_str()) != 0) {
            remove(tmpPath.c_str());
            if (outError) *outError = "Failed to finalize downloaded file";
            return false;
        }
    }
    if (rename(tmpPath.c_str(), destPath.c_str()) != 0) {
        remove(tmpPath.c_str());
        if (hadExisting) rename(bakPath.c_str(), destPath.c_str());
        if (outError) *outError = "Failed to finalize downloaded file";
        return false;
    }
    if (hadExisting) remove(bakPath.c_str());
    return true;
}

std::string HttpClient::urlEncode(const std::string& value) {
    // Pure C++ RFC 3986 percent-encoder (never fails open, no CURL* handle needed)
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size() * 3);
    for (unsigned char c : value) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0xF]);
            out.push_back(kHex[c & 0xF]);
        }
    }
    return out;
}

} // namespace ytm

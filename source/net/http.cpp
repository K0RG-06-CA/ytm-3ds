#include "net/http.hpp"

#include <3ds.h>
#include <curl/curl.h>
#include <cstdio>
#include <sys/stat.h>

namespace ytm {

namespace {

constexpr const char* kUserAgent        = "com.google.android.apps.youtube.music/6.42.52 (Linux; U; Android 13) gzip";
constexpr const char* kCustomCaPath     = "sdmc:/3ds/ytm-3ds/cacert.pem";
constexpr const char* kBundledCaPath    = "romfs:/certs/cacert.pem";
constexpr size_t      kMaxApiBodyBytes  = 4 * 1024 * 1024; // 4 MB safety cap for JSON API responses

LightLock g_curlLock{};
CURL* g_sharedCurl = nullptr;
bool g_initialized = false;

const char* resolveCaBundlePath() {
    struct stat st {};
    if (stat(kCustomCaPath, &st) == 0 && st.st_size > 0) {
        return kCustomCaPath;
    }
    if (stat(kBundledCaPath, &st) == 0 && st.st_size > 0) {
        return kBundledCaPath;
    }
    return nullptr;
}

size_t writeToStringCallback(void* contents, size_t size, size_t nmemb, void* userp) {
    size_t total = size * nmemb;
    auto* out = static_cast<std::string*>(userp);
    if (out->size() + total > kMaxApiBodyBytes) {
        return 0; // Abort oversized response to protect 3DS RAM
    }
    out->append(static_cast<const char*>(contents), total);
    return total;
}

struct FileDownloadCtx {
    FILE* fp = nullptr;
    std::atomic<bool>* cancelFlag = nullptr;
    std::function<void(size_t, size_t)> onProgress;
    size_t downloaded = 0;
};

size_t writeToFileCallback(void* contents, size_t size, size_t nmemb, void* userp) {
    auto* ctx = static_cast<FileDownloadCtx*>(userp);
    if (ctx->cancelFlag && ctx->cancelFlag->load()) {
        return 0;
    }
    size_t written = fwrite(contents, size, nmemb, ctx->fp);
    ctx->downloaded += written * size;
    return written * size;
}

int progressCallback(void* clientp, curl_off_t dltotal, curl_off_t dlnow, curl_off_t, curl_off_t) {
    auto* ctx = static_cast<FileDownloadCtx*>(clientp);
    if (ctx->cancelFlag && ctx->cancelFlag->load()) {
        return 1;
    }
    if (ctx->onProgress) {
        ctx->onProgress(static_cast<size_t>(dlnow), static_cast<size_t>(dltotal));
    }
    return 0;
}

bool applySecurityAndCommonOptions(CURL* curl, long timeoutSec, std::string* outErr = nullptr) {
    const char* caPath = resolveCaBundlePath();
    if (!caPath) {
        if (outErr) *outErr = "Missing TLS CA bundle (romfs:/certs/cacert.pem)";
        return false;
    }

    curl_easy_setopt(curl, CURLOPT_USERAGENT, kUserAgent);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeoutSec);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);

    // Strict HTTPS-only & TLS 1.2+ certificate verification (prevents MITM & downgrade attacks)
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl, CURLOPT_SSLVERSION, CURL_SSLVERSION_TLSv1_2);
    curl_easy_setopt(curl, CURLOPT_CAINFO, caPath);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    return true;
}

} // namespace

bool HttpClient::init() {
    if (g_initialized) return true;
    LightLock_Init(&g_curlLock);
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        return false;
    }
    // Persistent handle reuses TCP keep-alive & TLS 1.2 session tickets across API requests
    g_sharedCurl = curl_easy_init();
    g_initialized = true;
    return true;
}

void HttpClient::shutdown() {
    if (!g_initialized) return;
    LightLock_Lock(&g_curlLock);
    if (g_sharedCurl) {
        curl_easy_cleanup(g_sharedCurl);
        g_sharedCurl = nullptr;
    }
    LightLock_Unlock(&g_curlLock);
    curl_global_cleanup();
    g_initialized = false;
}

HttpResponse HttpClient::get(const std::string& url,
                             const std::vector<std::string>& headers,
                             long timeoutSec) {
    HttpResponse resp;
    LightLock_Lock(&g_curlLock);

    if (!g_sharedCurl) g_sharedCurl = curl_easy_init();
    CURL* curl = g_sharedCurl;
    if (!curl) {
        LightLock_Unlock(&g_curlLock);
        resp.error = "curl_easy_init failed";
        return resp;
    }

    curl_easy_reset(curl);
    if (!applySecurityAndCommonOptions(curl, timeoutSec, &resp.error)) {
        LightLock_Unlock(&g_curlLock);
        return resp;
    }

    struct curl_slist* headerList = nullptr;
    for (const auto& h : headers) {
        headerList = curl_slist_append(headerList, h.c_str());
    }

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeToStringCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &resp.body);
    if (headerList) {
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headerList);
    }

    CURLcode res = curl_easy_perform(curl);
    if (res != CURLE_OK) {
        resp.error = curl_easy_strerror(res);
    } else {
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &resp.statusCode);
    }

    if (headerList) {
        curl_slist_free_all(headerList);
    }
    LightLock_Unlock(&g_curlLock);
    return resp;
}

HttpResponse HttpClient::postJson(const std::string& url,
                                  const std::string& jsonBody,
                                  const std::vector<std::string>& headers,
                                  long timeoutSec) {
    HttpResponse resp;
    LightLock_Lock(&g_curlLock);

    if (!g_sharedCurl) g_sharedCurl = curl_easy_init();
    CURL* curl = g_sharedCurl;
    if (!curl) {
        LightLock_Unlock(&g_curlLock);
        resp.error = "curl_easy_init failed";
        return resp;
    }

    curl_easy_reset(curl);
    if (!applySecurityAndCommonOptions(curl, timeoutSec, &resp.error)) {
        LightLock_Unlock(&g_curlLock);
        return resp;
    }

    struct curl_slist* headerList = nullptr;
    headerList = curl_slist_append(headerList, "Content-Type: application/json");
    for (const auto& h : headers) {
        headerList = curl_slist_append(headerList, h.c_str());
    }

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, jsonBody.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(jsonBody.size()));
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headerList);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeToStringCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &resp.body);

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
                                std::atomic<bool>* cancelFlag,
                                std::function<void(size_t, size_t)> onProgress,
                                std::string* outError) {
    // Write to temporary file and rename atomically on success so partial downloads never corrupt SD cache
    std::string tmpPath = destPath + ".tmp";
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

    if (!applySecurityAndCommonOptions(curl, 120, outError)) {
        fclose(fp);
        remove(tmpPath.c_str());
        curl_easy_cleanup(curl);
        return false;
    }

    FileDownloadCtx ctx;
    ctx.fp = fp;
    ctx.cancelFlag = cancelFlag;
    ctx.onProgress = std::move(onProgress);

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeToFileCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progressCallback);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);

    CURLcode res = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);

    fclose(fp);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK || status < 200 || status >= 300 || ctx.downloaded == 0) {
        remove(tmpPath.c_str());
        if (outError) {
            *outError = (res != CURLE_OK) ? curl_easy_strerror(res) : ("HTTP " + std::to_string(status));
        }
        return false;
    }

    remove(destPath.c_str());
    if (rename(tmpPath.c_str(), destPath.c_str()) != 0) {
        remove(tmpPath.c_str());
        if (outError) *outError = "Failed to finalize downloaded file";
        return false;
    }
    return true;
}

std::string HttpClient::urlEncode(const std::string& value) {
    CURL* curl = curl_easy_init();
    if (!curl) return value;
    char* encoded = curl_easy_escape(curl, value.c_str(), static_cast<int>(value.size()));
    std::string result = encoded ? encoded : value;
    if (encoded) curl_free(encoded);
    curl_easy_cleanup(curl);
    return result;
}

} // namespace ytm

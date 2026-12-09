#include "net/http.hpp"

#include <curl/curl.h>
#include <cstdio>
#include <sys/stat.h>

namespace ytm {

namespace {

constexpr const char* kUserAgent = "com.google.android.apps.youtube.music/6.42.52 (Linux; U; Android 13) gzip";
constexpr const char* kCaBundlePath = "sdmc:/3ds/ytm-3ds/cacert.pem";

size_t writeToStringCallback(void* contents, size_t size, size_t nmemb, void* userp) {
    size_t total = size * nmemb;
    auto* out = static_cast<std::string*>(userp);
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
        return 0; // Abort transfer
    }
    size_t written = fwrite(contents, size, nmemb, ctx->fp);
    ctx->downloaded += written * size;
    return written * size;
}

int progressCallback(void* clientp, curl_off_t dltotal, curl_off_t dlnow, curl_off_t, curl_off_t) {
    auto* ctx = static_cast<FileDownloadCtx*>(clientp);
    if (ctx->cancelFlag && ctx->cancelFlag->load()) {
        return 1; // Non-zero aborts curl_easy_perform
    }
    if (ctx->onProgress) {
        ctx->onProgress(static_cast<size_t>(dlnow), static_cast<size_t>(dltotal));
    }
    return 0;
}

void applyCommonOptions(CURL* curl, long timeoutSec) {
    curl_easy_setopt(curl, CURLOPT_USERAGENT, kUserAgent);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeoutSec);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, ""); // Enable gzip/deflate if supported

    struct stat st {};
    if (stat(kCaBundlePath, &st) == 0) {
        curl_easy_setopt(curl, CURLOPT_CAINFO, kCaBundlePath);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    } else {
        // 3DS has no built-in root CA bundle for mbedTLS
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    }
}

} // namespace

bool HttpClient::init() {
    return curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
}

void HttpClient::shutdown() {
    curl_global_cleanup();
}

HttpResponse HttpClient::get(const std::string& url,
                             const std::vector<std::string>& headers,
                             long timeoutSec) {
    HttpResponse resp;
    CURL* curl = curl_easy_init();
    if (!curl) {
        resp.error = "curl_easy_init failed";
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
    applyCommonOptions(curl, timeoutSec);

    CURLcode res = curl_easy_perform(curl);
    if (res != CURLE_OK) {
        resp.error = curl_easy_strerror(res);
    } else {
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &resp.statusCode);
    }

    if (headerList) {
        curl_slist_free_all(headerList);
    }
    curl_easy_cleanup(curl);
    return resp;
}

HttpResponse HttpClient::postJson(const std::string& url,
                                  const std::string& jsonBody,
                                  const std::vector<std::string>& headers,
                                  long timeoutSec) {
    HttpResponse resp;
    CURL* curl = curl_easy_init();
    if (!curl) {
        resp.error = "curl_easy_init failed";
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
    applyCommonOptions(curl, timeoutSec);

    CURLcode res = curl_easy_perform(curl);
    if (res != CURLE_OK) {
        resp.error = curl_easy_strerror(res);
    } else {
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &resp.statusCode);
    }

    curl_slist_free_all(headerList);
    curl_easy_cleanup(curl);
    return resp;
}

bool HttpClient::downloadToFile(const std::string& url,
                                const std::string& destPath,
                                std::atomic<bool>* cancelFlag,
                                std::function<void(size_t, size_t)> onProgress,
                                std::string* outError) {
    FILE* fp = fopen(destPath.c_str(), "wb");
    if (!fp) {
        if (outError) *outError = "Cannot open destination file";
        return false;
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        fclose(fp);
        if (outError) *outError = "curl_easy_init failed";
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
    applyCommonOptions(curl, 120);

    CURLcode res = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);

    fclose(fp);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK || status < 200 || status >= 300) {
        remove(destPath.c_str());
        if (outError) {
            *outError = (res != CURLE_OK) ? curl_easy_strerror(res) : ("HTTP " + std::to_string(status));
        }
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

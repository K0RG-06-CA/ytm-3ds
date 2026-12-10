#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace ytm {

struct HttpResponse {
    long statusCode = 0;
    std::string body;
    std::string error;
    bool ok() const { return error.empty() && statusCode >= 200 && statusCode < 300; }
};

class HttpClient {
public:
    static constexpr size_t kDefaultMaxDownloadBytes = 64 * 1024 * 1024; // 64 MB audio cap
    static constexpr size_t kMaxThumbnailBytes       = 2 * 1024 * 1024;  // 2 MB thumbnail cap

    static bool init();
    static void shutdown();

    static HttpResponse get(const std::string& url,
                            const std::vector<std::string>& headers = {},
                            long timeoutSec = 15,
                            std::atomic<bool>* cancelFlag = nullptr,
                            bool allowPlainHttp = false);

    static HttpResponse postJson(const std::string& url,
                                 const std::string& jsonBody,
                                 const std::vector<std::string>& headers = {},
                                 long timeoutSec = 15,
                                 std::atomic<bool>* cancelFlag = nullptr);

    static bool downloadToFile(const std::string& url,
                               const std::string& destPath,
                               size_t maxBytes = kDefaultMaxDownloadBytes,
                               std::atomic<bool>* cancelFlag = nullptr,
                               std::function<void(size_t, size_t)> onProgress = nullptr,
                               std::string* outError = nullptr,
                               const char* userAgent = nullptr,
                               const std::vector<std::string>& extraHeaders = {},
                               bool allowPlainHttp = false);

    static std::string urlEncode(const std::string& value);
};

} // namespace ytm

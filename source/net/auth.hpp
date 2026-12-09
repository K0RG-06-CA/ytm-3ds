#pragma once

#include <string>
#include <vector>

namespace ytm {

class YtmAuth {
public:
    static constexpr const char* kCookiePath = "sdmc:/3ds/ytm-3ds/cookies.txt";

    // Loads cookies.txt (supports both Netscape cookies.txt and raw Cookie header format)
    static bool loadFromSd();

    static bool isSignedIn();
    static std::string statusSummary();

    // Returns Cookie + Authorization: SAPISIDHASH + X-Origin headers when signed in
    static std::vector<std::string> buildAuthHeaders();

private:
    static std::string computeSapisidHash(const std::string& sapisid, long long timestamp);

    static std::string s_cookieHeader;
    static std::string s_sapisid;
    static bool s_signedIn;
};

} // namespace ytm

#pragma once

#include <string>
#include <vector>

namespace ytm {

class YtmAuth {
public:
    static constexpr const char* kCookiePath = "sdmc:/3ds/ytm-3ds/cookies.txt";

    // Loads cookies.txt (supports Netscape cookies.txt, raw Cookie header, or cURL/fetch snippets)
    static bool loadFromSd();
    // Parses raw cookie/cURL/Netscape text, saves to SD card, and signs in on success
    static bool saveAndLoadRaw(const std::string& rawInput, std::string* outError = nullptr);
    // Securely zeroes in-memory secrets and deletes cookies.txt from SD
    static void signOut();
    // Securely zeroes in-memory cookie/SAPISID secrets
    static void clear();

    static bool isSignedIn();
    static std::string statusSummary();
    static void setAuthUser(int index);
    static int authUser();

    // Returns Cookie + Authorization: SAPISIDHASH + X-Origin headers when signed in
    static std::vector<std::string> buildAuthHeaders();

private:
    static bool commitCookies(void* cookieMapPtr);
    static std::string computeSapisidHash(const std::string& sapisid, long long timestamp);

    static std::string s_cookieHeader;
    static std::string s_sapisid;
    static bool s_signedIn;
    static int s_authUser;
};

} // namespace ytm

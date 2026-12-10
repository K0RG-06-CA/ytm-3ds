#pragma once

#include <string>

namespace ytm {

enum class LoginPortalEvent {
    None = 0,
    SignedIn,
    ProxySaved,
    Error
};

// Lightweight non-blocking local Wi-Fi HTTP portal (http://<3DS-IP>:8080)
// so users can sign in or configure their self-hosted audio proxy from a phone/PC browser.
class LoginPortal {
public:
    LoginPortal() = default;
    ~LoginPortal();

    LoginPortal(const LoginPortal&) = delete;
    LoginPortal& operator=(const LoginPortal&) = delete;

    bool start(uint16_t port = 8080,
               const std::string& currentProxyUrl = {},
               const std::string& currentProxyToken = {});
    void stop();
    bool isRunning() const { return m_listenFd >= 0; }

    // Non-blocking poll called from the main loop; returns SignedIn/ProxySaved on success.
    LoginPortalEvent poll(std::string* outMessage = nullptr);

    std::string url() const { return m_url; }
    std::string pin() const { return m_pin; }
    double secondsRemaining() const; // 0 when not running / expired
    std::string submittedProxyUrl() const { return m_submittedProxyUrl; }
    std::string submittedProxyToken() const { return m_submittedProxyToken; }
    bool hasSubmittedProxy() const { return m_hasSubmittedProxy; }

private:
    bool handleClient(int clientFd, std::string& outMsg, bool& outSignedIn, bool& outProxySaved);

    int m_listenFd = -1;
    uint16_t m_port = 8080;
    int m_failedAttempts = 0;
    uint64_t m_expiresAtMs = 0;
    std::string m_expectedHost;
    std::string m_url;
    std::string m_pin;
    std::string m_initialProxyUrl;
    std::string m_initialProxyToken;
    std::string m_submittedProxyUrl;
    std::string m_submittedProxyToken;
    bool m_hasSubmittedProxy = false;
};

} // namespace ytm

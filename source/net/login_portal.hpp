#pragma once

#include <string>

namespace ytm {

enum class LoginPortalEvent {
    None = 0,
    SignedIn,
    Error
};

// Lightweight non-blocking local Wi-Fi HTTP portal (http://<3DS-IP>:8080)
// so users can sign in from a phone or PC browser without removing the SD card.
class LoginPortal {
public:
    LoginPortal() = default;
    ~LoginPortal();

    LoginPortal(const LoginPortal&) = delete;
    LoginPortal& operator=(const LoginPortal&) = delete;

    bool start(uint16_t port = 8080);
    void stop();
    bool isRunning() const { return m_listenFd >= 0; }

    // Non-blocking poll called from the main loop; returns SignedIn once auth succeeds.
    LoginPortalEvent poll(std::string* outMessage = nullptr);

    std::string url() const { return m_url; }
    std::string pin() const { return m_pin; }

private:
    bool handleClient(int clientFd, std::string& outMsg, bool& outSignedIn);

    int m_listenFd = -1;
    uint16_t m_port = 8080;
    std::string m_url;
    std::string m_pin;
};

} // namespace ytm

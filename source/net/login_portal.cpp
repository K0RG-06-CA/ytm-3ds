#include "net/login_portal.hpp"
#include "net/auth.hpp"
#include "storage/sd_library.hpp"

#include <3ds.h>
#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/platform_util.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace ytm {

namespace {

constexpr size_t kMaxHttpReqBytes = 72 * 1024; // 72 KB cap (64 KB cookies + headers)
constexpr int    kMaxPinAttempts  = 5;
constexpr u64    kPortalTtlMs     = 180000ULL; // 3-minute auto-expiry

void zeroizeStr(std::string& s) {
    if (!s.empty()) {
        mbedtls_platform_zeroize(&s[0], s.size());
        s.clear();
    }
}

bool constantTimeEq(const std::string& a, const std::string& b) {
    if (a.empty() && b.empty()) return false;
    unsigned char diff = (a.size() != b.size()) ? 1 : 0;
    size_t n = a.size() > b.size() ? a.size() : b.size();
    for (size_t i = 0; i < n; ++i) {
        unsigned char ca = (i < a.size()) ? static_cast<unsigned char>(a[i]) : 0;
        unsigned char cb = (i < b.size()) ? static_cast<unsigned char>(b[i]) : 0;
        diff |= static_cast<unsigned char>(ca ^ cb);
    }
    return diff == 0;
}

std::string generatePin6() {
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context ctr;
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&ctr);
    static const unsigned char kPers[] = "ytm3ds-wifi-pin";
    uint32_t pin = 0;
    bool ok = false;
    if (mbedtls_ctr_drbg_seed(&ctr, mbedtls_entropy_func, &entropy, kPers, sizeof(kPers) - 1) == 0) {
        // Rejection sampling: 4294000000 is the largest multiple of 10^6 below 2^32.
        for (int tries = 0; tries < 16 && !ok; ++tries) {
            unsigned char rb[4]{};
            if (mbedtls_ctr_drbg_random(&ctr, rb, sizeof(rb)) != 0) break;
            uint32_t val = (static_cast<uint32_t>(rb[0]) << 24) |
                           (static_cast<uint32_t>(rb[1]) << 16) |
                           (static_cast<uint32_t>(rb[2]) << 8) |
                           static_cast<uint32_t>(rb[3]);
            mbedtls_platform_zeroize(rb, sizeof(rb));
            if (val < 4294000000u) {
                pin = val % 1000000u;
                ok = true;
            }
        }
    }
    mbedtls_ctr_drbg_free(&ctr);
    mbedtls_entropy_free(&entropy);
    if (!ok) return {};
    char buf[8]{};
    snprintf(buf, sizeof(buf), "%06u", static_cast<unsigned>(pin));
    return std::string(buf);
}

std::string trimAscii(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

std::string urlDecode(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '+') {
            out.push_back(' ');
        } else if (in[i] == '%' && i + 2 < in.size()) {
            auto hexVal = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            int hi = hexVal(in[i + 1]);
            int lo = hexVal(in[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
            } else {
                out.push_back(in[i]);
            }
        } else {
            out.push_back(in[i]);
        }
    }
    return out;
}

std::string extractFormField(const std::string& body, const std::string& key) {
    std::string needle = key + "=";
    size_t pos = 0;
    while (pos < body.size()) {
        size_t amp = body.find('&', pos);
        std::string pair = (amp == std::string::npos) ? body.substr(pos) : body.substr(pos, amp - pos);
        if (pair.rfind(needle, 0) == 0) {
            return urlDecode(pair.substr(needle.size()));
        }
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }
    return {};
}

std::string htmlEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&':  out += "&amp;";  break;
            case '<':  out += "&lt;";   break;
            case '>':  out += "&gt;";   break;
            case '"':  out += "&quot;"; break;
            case '\'': out += "&#39;";  break;
            default:   out.push_back(c); break;
        }
    }
    return out;
}

bool sendAll(int fd, const char* data, size_t len) {
    size_t sent = 0;
    int idleTries = 0;
    while (sent < len) {
        struct pollfd pfd {};
        pfd.fd = fd;
        pfd.events = POLLOUT;
        int pr = ::poll(&pfd, 1, 1500);
        if (pr < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (pr == 0) {
            if (++idleTries >= 3) return false;
            continue;
        }
        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            return false;
        }
        size_t chunk = len - sent;
        if (chunk > 1024) chunk = 1024;
        ssize_t n = send(fd, data + sent, chunk, 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                svcSleepThread(2 * 1000 * 1000);
                continue;
            }
            return false;
        }
        if (n == 0) return false;
        sent += static_cast<size_t>(n);
        idleTries = 0;
    }
    return true;
}

void sendHttpResponse(int fd, int status, const char* statusText, const std::string& html) {
    char hdr[256];
    int hlen = snprintf(hdr, sizeof(hdr),
                        "HTTP/1.1 %d %s\r\n"
                        "Content-Type: text/html; charset=utf-8\r\n"
                        "Content-Length: %u\r\n"
                        "Cache-Control: no-store\r\n"
                        "Connection: close\r\n\r\n",
                        status, statusText, static_cast<unsigned>(html.size()));
    if (hlen <= 0) return;

    std::string resp;
    resp.reserve(static_cast<size_t>(hlen) + html.size());
    resp.append(hdr, static_cast<size_t>(hlen));
    resp.append(html);
    sendAll(fd, resp.data(), resp.size());
}

void sendNoContent(int fd) {
    static constexpr const char kResp[] =
        "HTTP/1.1 204 No Content\r\n"
        "Content-Length: 0\r\n"
        "Connection: close\r\n\r\n";
    sendAll(fd, kResp, sizeof(kResp) - 1);
}

void gracefulClose(int fd) {
    shutdown(fd, SHUT_WR);
    char drain[256];
    u64 deadline = osGetTime() + 500;
    while (osGetTime() < deadline) {
        struct pollfd pfd {};
        pfd.fd = fd;
        pfd.events = POLLIN;
        int pr = ::poll(&pfd, 1, 50);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) continue;
        ssize_t n = recv(fd, drain, sizeof(drain), 0);
        if (n == 0) break;
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
            break;
        }
    }
    close(fd);
}

std::string buildLoginPage(const std::string& errorMsg,
                           const std::string& proxyUrl,
                           const std::string& proxyToken) {
    std::string errHtml;
    if (!errorMsg.empty()) {
        errHtml = "<div class='err'>" + htmlEscape(errorMsg) + "</div>";
    }
    return std::string(
        "<!doctype html><html><head><meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>YTM-3DS Setup</title>"
        "<style>"
        "body{font-family:-apple-system,Segoe UI,sans-serif;background:#e8f3fa;color:#0e2438;margin:0;padding:18px;}"
        ".card{max-width:520px;margin:0 auto;background:#fff;border:1px solid #7da2ce;border-radius:10px;padding:18px;box-shadow:0 6px 20px rgba(10,40,70,.12);}"
        "h1{margin:0 0 6px;font-size:22px;color:#083868;}"
        "h2{margin:16px 0 6px;font-size:15px;color:#0b4b82;border-top:1px solid #dce8f2;padding-top:12px;}"
        "p,li{font-size:14px;line-height:1.45;}"
        "label{display:block;font-weight:600;margin:10px 0 4px;font-size:13px;}"
        "input[type=text],input[type=password],textarea{width:100%;box-sizing:border-box;padding:9px;border:1px solid #8aa8c8;border-radius:6px;font-size:14px;}"
        "textarea{min-height:95px;font-family:monospace;}"
        "button{margin-top:14px;width:100%;padding:12px;border:0;border-radius:6px;background:#0c72c8;color:#fff;font-size:16px;font-weight:600;cursor:pointer;}"
        "button:hover{background:#095ca3;}"
        ".err{background:#fde8e8;border:1px solid #e06c6c;color:#7f1d1d;padding:10px;border-radius:6px;margin:10px 0;font-size:14px;}"
        ".warn{background:#fff8e1;border:1px solid #e6c25b;color:#664d03;padding:8px 10px;border-radius:6px;margin:8px 0;font-size:12px;}"
        ".tip{font-size:12px;color:#3d5a75;margin-top:4px;}"
        "</style></head><body><div class='card'>"
        "<h1>YTM-3DS Wi-Fi Setup</h1>"
        "<div class='warn'>Use only on your trusted home Wi-Fi (local HTTP). Portal auto-closes in 3 minutes or after 5 failed PIN attempts.</div>") +
        errHtml +
        "<form method='POST' action='/login'>"
        "<label for='pin'>6-Digit PIN (from 3DS / 2DS screen)</label>"
        "<input id='pin' name='pin' type='text' inputmode='numeric' maxlength='6' required placeholder='123456'>"
        "<h2>1. Self-Hosted Audio Proxy (for streaming)</h2>"
        "<label for='proxy_url'>Proxy URL (e.g. http://192.168.1.50:8787 or https://...)</label>"
        "<input id='proxy_url' name='proxy_url' type='text' maxlength='256' value='" + htmlEscape(proxyUrl) + "' placeholder='http://192.168.1.50:8787'>"
        "<label for='proxy_token'>Proxy Token (X-Proxy-Token)</label>"
        "<input id='proxy_token' name='proxy_token' type='password' maxlength='256' value='' placeholder='your-proxy-token'>"
        "<div class='tip'>Run <code>python3 proxy/ytm_proxy.py</code> on your PC/Pi/VPS. Leave the token blank to keep the saved token.</div>"
        "<h2>2. YouTube Music Cookies (optional if already signed in)</h2>"
        "<label for='file'>Load cookies.txt file</label>"
        "<input id='file' type='file' accept='.txt,text/plain'>"
        "<label for='cookies'>Or paste Cookie header / Copy as cURL / cookies.txt</label>"
        "<textarea id='cookies' name='cookies' placeholder='Optional if only updating Proxy URL/Token'></textarea>"
        "<button type='submit'>Save &amp; Connect</button>"
        "</form>"
        "<script>"
        "document.getElementById('file').addEventListener('change',function(e){"
        "var f=e.target.files[0];if(!f)return;"
        "var r=new FileReader();r.onload=function(){document.getElementById('cookies').value=r.result;};"
        "r.readAsText(f);});"
        "</script></div></body></html>";
}

std::string buildSuccessPage(const std::string& detail) {
    return "<!doctype html><html><head><meta charset='utf-8'>"
           "<meta name='viewport' content='width=device-width,initial-scale=1'>"
           "<title>YTM-3DS Connected</title>"
           "<style>body{font-family:-apple-system,Segoe UI,sans-serif;background:#e8f7ee;color:#0d3b22;padding:24px;}"
           ".card{max-width:440px;margin:30px auto;background:#fff;border:1px solid #4caf73;border-radius:10px;padding:22px;text-align:center;}"
           "h1{margin:0 0 8px;color:#0c7a36;}</style></head><body><div class='card'>"
           "<h1>Saved!</h1><p>" + htmlEscape(detail) + "</p>"
           "<p>You can close this tab.</p></div></body></html>";
}

bool isHostAllowed(const std::string& hdrs, const std::string& expectedHost) {
    size_t p = 0;
    int hostCount = 0;
    std::string seenHost;
    while (p < hdrs.size()) {
        size_t nl = hdrs.find("\r\n", p);
        std::string line = (nl == std::string::npos) ? hdrs.substr(p) : hdrs.substr(p, nl - p);
        if (line.size() > 5 && strncasecmp(line.c_str(), "Host:", 5) == 0) {
            ++hostCount;
            seenHost = trimAscii(line.substr(5));
        }
        if (nl == std::string::npos) break;
        p = nl + 2;
    }
    return hostCount == 1 && seenHost == expectedHost;
}

bool hasTransferEncoding(const std::string& hdrs) {
    size_t p = 0;
    while (p < hdrs.size()) {
        size_t nl = hdrs.find("\r\n", p);
        std::string line = (nl == std::string::npos) ? hdrs.substr(p) : hdrs.substr(p, nl - p);
        size_t colon = line.find(':');
        if (colon != std::string::npos) {
            std::string name = trimAscii(line.substr(0, colon));
            if (name.size() == 17 && strncasecmp(name.c_str(), "Transfer-Encoding", 17) == 0) {
                return true;
            }
        }
        if (nl == std::string::npos) break;
        p = nl + 2;
    }
    return false;
}

} // namespace

LoginPortal::~LoginPortal() {
    stop();
}

double LoginPortal::secondsRemaining() const {
    if (m_listenFd < 0 || m_expiresAtMs == 0) return 0.0;
    double ms = static_cast<double>(m_expiresAtMs) - static_cast<double>(osGetTime());
    return ms > 0.0 ? ms / 1000.0 : 0.0;
}

bool LoginPortal::start(uint16_t port,
                        const std::string& currentProxyUrl,
                        const std::string& currentProxyToken) {
    stop();

    std::string pin = generatePin6();
    if (pin.empty()) return false; // fail closed: no weak PIN, no portal

    u32 ip = static_cast<u32>(gethostid());
    if (ip == 0) return false;

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;

    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    struct sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = INADDR_ANY;

    if (bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0 || listen(fd, 5) < 0) {
        close(fd);
        return false;
    }

    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }

    struct in_addr inAddr {};
    inAddr.s_addr = ip;
    char ipBuf[32]{};
    const char* ipStr = inet_ntoa(inAddr);
    snprintf(ipBuf, sizeof(ipBuf), "%s", ipStr ? ipStr : "0.0.0.0");

    m_listenFd = fd;
    m_port = port;
    m_failedAttempts = 0;
    m_expiresAtMs = osGetTime() + kPortalTtlMs;
    m_expectedHost = std::string(ipBuf) + ":" + std::to_string(port);
    m_url = "http://" + m_expectedHost;
    m_pin = std::move(pin);
    m_initialProxyUrl = currentProxyUrl;
    m_initialProxyToken = currentProxyToken;
    m_submittedProxyUrl.clear();
    m_submittedProxyToken.clear();
    m_hasSubmittedProxy = false;
    return true;
}

void LoginPortal::stop() {
    if (m_listenFd >= 0) {
        close(m_listenFd);
        m_listenFd = -1;
    }
    m_failedAttempts = 0;
    m_expiresAtMs = 0;
    m_expectedHost.clear();
    m_url.clear();
    zeroizeStr(m_pin);
    zeroizeStr(m_initialProxyToken);
    zeroizeStr(m_initialProxyUrl);
    zeroizeStr(m_submittedProxyToken);
    zeroizeStr(m_submittedProxyUrl);
    m_hasSubmittedProxy = false;
}

LoginPortalEvent LoginPortal::poll(std::string* outMessage) {
    if (m_listenFd < 0) return LoginPortalEvent::None;

    if (m_expiresAtMs > 0 && osGetTime() >= m_expiresAtMs) {
        stop();
        if (outMessage) *outMessage = "Wi-Fi Portal expired (3 min timeout)";
        return LoginPortalEvent::Error;
    }

    LoginPortalEvent lastEvent = LoginPortalEvent::None;
    for (int handled = 0; handled < 4; ++handled) {
        struct sockaddr_in clientAddr {};
        socklen_t clientLen = sizeof(clientAddr);
        int clientFd = accept(m_listenFd, reinterpret_cast<struct sockaddr*>(&clientAddr), &clientLen);
        if (clientFd < 0) {
            break;
        }

        int flags = fcntl(clientFd, F_GETFL, 0);
        if (flags >= 0) {
            fcntl(clientFd, F_SETFL, flags | O_NONBLOCK);
        }

        if (m_expiresAtMs > 0 && osGetTime() >= m_expiresAtMs) {
            gracefulClose(clientFd);
            stop();
            if (outMessage) *outMessage = "Wi-Fi Portal expired (3 min timeout)";
            return LoginPortalEvent::Error;
        }

        std::string msg;
        bool signedIn = false;
        bool proxySaved = false;
        handleClient(clientFd, msg, signedIn, proxySaved);
        gracefulClose(clientFd);

        if (outMessage && !msg.empty()) *outMessage = msg;
        if (signedIn) {
            stop();
            return LoginPortalEvent::SignedIn;
        }
        if (proxySaved) {
            stop();
            return LoginPortalEvent::ProxySaved;
        }
        if (m_failedAttempts >= kMaxPinAttempts) {
            stop();
            if (outMessage) *outMessage = "Wi-Fi Portal locked (too many PIN attempts)";
            return LoginPortalEvent::Error;
        }
        if (!msg.empty()) {
            lastEvent = LoginPortalEvent::Error;
        }
    }
    return lastEvent;
}

bool LoginPortal::handleClient(int clientFd, std::string& outMsg, bool& outSignedIn, bool& outProxySaved) {
    std::string req;
    req.reserve(4096);
    struct ReqZeroizer {
        std::string& s;
        ~ReqZeroizer() { zeroizeStr(s); }
    };
    ReqZeroizer reqGuard{req};
    char buf[2048];
    struct BufZeroizer {
        char* p;
        size_t n;
        ~BufZeroizer() { mbedtls_platform_zeroize(p, n); }
    };
    BufZeroizer bufGuard{buf, sizeof(buf)};
    size_t contentLength = 0;
    int clCount = 0;
    bool clInvalid = false;
    size_t headerEnd = std::string::npos;
    u64 deadline = osGetTime() + 3000;

    while (req.size() < kMaxHttpReqBytes && osGetTime() < deadline) {
        struct pollfd pfd {};
        pfd.fd = clientFd;
        pfd.events = POLLIN;
        int pr = ::poll(&pfd, 1, 200);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) {
            if (req.empty() && osGetTime() + 2400 < deadline) continue;
            if (req.empty()) break;
            continue;
        }
        if (pfd.revents & (POLLERR | POLLNVAL)) break;

        ssize_t n = recv(clientFd, buf, sizeof(buf), 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        req.append(buf, static_cast<size_t>(n));

        if (headerEnd == std::string::npos) {
            headerEnd = req.find("\r\n\r\n");
            if (headerEnd != std::string::npos) {
                std::string hdrs = req.substr(0, headerEnd);
                size_t p = 0;
                while (p < hdrs.size()) {
                    size_t nl = hdrs.find("\r\n", p);
                    std::string line = (nl == std::string::npos) ? hdrs.substr(p) : hdrs.substr(p, nl - p);
                    if (!line.empty() && (line[0] == ' ' || line[0] == '\t')) {
                        clInvalid = true; // folded header line: reject framing tricks
                    }
                    if (line.size() > 15 && strncasecmp(line.c_str(), "Content-Length:", 15) == 0) {
                        ++clCount;
                        const char* p = line.c_str() + 15;
                        while (*p == ' ' || *p == '\t') ++p;
                        errno = 0;
                        char* endp = nullptr;
                        long cl = std::strtol(p, &endp, 10);
                        bool valid = (errno == 0 && endp != p && cl >= 0 &&
                                      static_cast<size_t>(cl) <= kMaxHttpReqBytes);
                        if (valid) {
                            while (*endp == ' ' || *endp == '\t') ++endp;
                            valid = (*endp == '\0');
                        }
                        if (valid && clCount == 1) {
                            contentLength = static_cast<size_t>(cl);
                        } else {
                            clInvalid = true;
                        }
                    }
                    if (nl == std::string::npos) break;
                    p = nl + 2;
                }
            }
        }
        if (headerEnd != std::string::npos) {
            size_t bodyHave = req.size() - (headerEnd + 4);
            if (bodyHave >= contentLength) break;
        }
    }

    if (req.empty() || headerEnd == std::string::npos) {
        return false;
    }

    std::string hdrs = req.substr(0, headerEnd);
    if (clCount > 1 || clInvalid) {
        sendHttpResponse(clientFd, 400, "Bad Request", "<html><body>Bad Content-Length</body></html>");
        return false;
    }
    if (hasTransferEncoding(hdrs)) {
        sendHttpResponse(clientFd, 400, "Bad Request", "<html><body>Bad request</body></html>");
        return false;
    }
    // Q5: Reject DNS rebinding / mismatched Host headers
    if (!isHostAllowed(hdrs, m_expectedHost)) {
        sendHttpResponse(clientFd, 403, "Forbidden", "<html><body>Invalid Host header</body></html>");
        return false;
    }

    size_t firstLineEnd = hdrs.find("\r\n");
    std::string reqLine = (firstLineEnd == std::string::npos) ? hdrs : hdrs.substr(0, firstLineEnd);

    if (m_expiresAtMs > 0 && osGetTime() >= m_expiresAtMs) {
        sendHttpResponse(clientFd, 403, "Forbidden", "<html><body>Portal expired</body></html>");
        outMsg = "Wi-Fi Portal expired (3 min timeout)";
        return false;
    }

    if (reqLine.rfind("GET /favicon.ico ", 0) == 0) {
        sendNoContent(clientFd);
        return true;
    }

    if (reqLine.rfind("GET / ", 0) == 0) {
        // Unauthenticated GET reveals nothing saved: no proxy URL, no token state.
        sendHttpResponse(clientFd, 200, "OK", buildLoginPage("", "", ""));
        return true;
    }

    if (reqLine.rfind("POST /login ", 0) == 0) {
        if (clCount != 1 || req.size() < headerEnd + 4 + contentLength) {
            sendHttpResponse(clientFd, 400, "Bad Request", "<html><body>Incomplete body</body></html>");
            return false;
        }
        if (m_expiresAtMs > 0 && osGetTime() >= m_expiresAtMs) {
            sendHttpResponse(clientFd, 403, "Forbidden", "<html><body>Portal expired</body></html>");
            outMsg = "Wi-Fi Portal expired (3 min timeout)";
            return false;
        }
        std::string body = req.substr(headerEnd + 4, contentLength);
        std::string submittedPin = trimAscii(extractFormField(body, "pin"));
        std::string cookiesText = trimAscii(extractFormField(body, "cookies"));
        std::string proxyUrl = trimAscii(extractFormField(body, "proxy_url"));
        std::string proxyToken = trimAscii(extractFormField(body, "proxy_token"));
        zeroizeStr(body);

        bool pinOk = constantTimeEq(submittedPin, m_pin);
        zeroizeStr(submittedPin);
        if (!pinOk) {
            ++m_failedAttempts;
            int left = kMaxPinAttempts - m_failedAttempts;
            std::string err = (left > 0)
                ? ("Incorrect PIN (" + std::to_string(left) + " attempts left).")
                : "Too many failed PIN attempts. Portal closed.";
            sendHttpResponse(clientFd, 403, "Forbidden", buildLoginPage(err, proxyUrl, proxyToken));
            outMsg = "Portal: wrong PIN";
            zeroizeStr(cookiesText);
            zeroizeStr(proxyToken);
            return false;
        }

        // Strip trailing slash from proxyUrl
        while (!proxyUrl.empty() && proxyUrl.back() == '/') {
            proxyUrl.pop_back();
        }
        auto hasControlOrSpace = [](const std::string& s) {
            for (unsigned char c : s) {
                if (c <= 0x20 || c == 0x7F) return true;
            }
            return false;
        };
        bool proxyShapeOk = !hasControlOrSpace(proxyUrl) && !hasControlOrSpace(proxyToken) &&
            (proxyUrl.empty() || proxyUrl.rfind("http://", 0) == 0 || proxyUrl.rfind("https://", 0) == 0);
        if (!proxyShapeOk) {
            sendHttpResponse(clientFd, 400, "Bad Request",
                             buildLoginPage("Invalid proxy URL or token.", proxyUrl, ""));
            outMsg = "Portal: invalid proxy input";
            zeroizeStr(cookiesText);
            zeroizeStr(proxyToken);
            return false;
        }
        bool hasProxy = !proxyUrl.empty() && proxyUrl.size() <= 256 && proxyToken.size() <= 256;
        if (hasProxy) {
            m_submittedProxyUrl = proxyUrl;
            m_submittedProxyToken = proxyToken.empty() ? m_initialProxyToken : proxyToken;
            m_hasSubmittedProxy = true;
        }

        if (!cookiesText.empty()) {
            SdLibrary::ensureDirectories();
            std::string err;
            bool savedOk = YtmAuth::saveAndLoadRaw(cookiesText, &err);
            zeroizeStr(cookiesText);
            zeroizeStr(proxyToken);
            if (savedOk) {
                sendHttpResponse(clientFd, 200, "OK",
                                 buildSuccessPage(hasProxy
                                     ? "YouTube Music account and Stream Proxy saved on your 3DS / 2DS."
                                     : "YouTube Music account saved on your 3DS / 2DS."));
                outMsg = hasProxy ? "Signed in + Proxy saved!" : "Signed in via Wi-Fi portal!";
                outSignedIn = true;
                zeroizeStr(proxyToken);
                return true;
            } else {
                sendHttpResponse(clientFd, 400, "Bad Request",
                                 buildLoginPage(err.empty() ? "Invalid cookies." : err, proxyUrl, proxyToken));
                outMsg = "Portal: " + (err.empty() ? "invalid cookies" : err);
                return false;
            }
        }

        if (hasProxy) {
            sendHttpResponse(clientFd, 200, "OK",
                             buildSuccessPage("Stream Proxy URL and Token saved on your 3DS / 2DS."));
            outMsg = "Stream Proxy saved!";
            outProxySaved = true;
            zeroizeStr(cookiesText);
            zeroizeStr(proxyToken);
            return true;
        }

        sendHttpResponse(clientFd, 400, "Bad Request",
                         buildLoginPage("Enter a Proxy URL or YouTube Music cookies.", proxyUrl, proxyToken));
        outMsg = "Portal: nothing submitted";
        zeroizeStr(cookiesText);
        zeroizeStr(proxyToken);
        return false;
    }

    sendHttpResponse(clientFd, 404, "Not Found", "<html><body>Not Found</body></html>");
    return false;
}

} // namespace ytm

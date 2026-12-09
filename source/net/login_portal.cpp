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
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace ytm {

namespace {

constexpr size_t kMaxHttpReqBytes = 72 * 1024; // 72 KB cap (64 KB cookies + headers)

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
                svcSleepThread(2 * 1000 * 1000); // 2 ms backoff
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

// Graceful TCP half-close + drain so 3DS soc:u sends FIN instead of RST on close().
void gracefulClose(int fd) {
    shutdown(fd, SHUT_WR);
    char drain[256];
    u64 deadline = osGetTime() + 500; // Wait up to 500 ms for peer FIN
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
        if (n == 0) break; // Peer cleanly closed
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
            break;
        }
    }
    close(fd);
}

std::string buildLoginPage(const std::string& errorMsg) {
    std::string errHtml;
    if (!errorMsg.empty()) {
        errHtml = "<div class='err'>" + htmlEscape(errorMsg) + "</div>";
    }
    return std::string(
        "<!doctype html><html><head><meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>YTM-3DS Sign In</title>"
        "<style>"
        "body{font-family:-apple-system,Segoe UI,sans-serif;background:#e8f3fa;color:#0e2438;margin:0;padding:18px;}"
        ".card{max-width:520px;margin:0 auto;background:#fff;border:1px solid #7da2ce;border-radius:10px;padding:18px;box-shadow:0 6px 20px rgba(10,40,70,.12);}"
        "h1{margin:0 0 6px;font-size:22px;color:#083868;}"
        "p,li{font-size:14px;line-height:1.45;}"
        "ol{padding-left:20px;margin:10px 0 14px;}"
        "label{display:block;font-weight:600;margin:12px 0 5px;font-size:14px;}"
        "input[type=text],textarea{width:100%;box-sizing:border-box;padding:10px;border:1px solid #8aa8c8;border-radius:6px;font-size:14px;}"
        "textarea{min-height:110px;font-family:monospace;}"
        ".row{display:flex;gap:10px;align-items:center;margin-top:8px;}"
        "button{margin-top:14px;width:100%;padding:12px;border:0;border-radius:6px;background:#0c72c8;color:#fff;font-size:16px;font-weight:600;cursor:pointer;}"
        "button:hover{background:#095ca3;}"
        ".err{background:#fde8e8;border:1px solid #e06c6c;color:#7f1d1d;padding:10px;border-radius:6px;margin:10px 0;font-size:14px;}"
        ".tip{font-size:12px;color:#3d5a75;margin-top:6px;}"
        "</style></head><body><div class='card'>"
        "<h1>YTM-3DS Sign In</h1>"
        "<p>Send your YouTube Music session directly to your 3DS / 2DS over local Wi-Fi.</p>") +
        errHtml +
        "<ol>"
        "<li>Open <a href='https://music.youtube.com' target='_blank' rel='noopener'>music.youtube.com</a> and sign in.</li>"
        "<li>Use any of these: select a <b>cookies.txt</b> file below, paste your <b>Cookie:</b> header, or paste <b>Copy as cURL</b> from DevTools Network tab.</li>"
        "<li>Enter the 4-digit PIN shown on your 3DS / 2DS and tap <b>Connect</b>.</li>"
        "</ol>"
        "<form method='POST' action='/login'>"
        "<label for='pin'>4-Digit PIN (from 3DS / 2DS screen)</label>"
        "<input id='pin' name='pin' type='text' inputmode='numeric' maxlength='4' required placeholder='1234'>"
        "<label for='file'>Option 1: Load cookies.txt file</label>"
        "<input id='file' type='file' accept='.txt,text/plain'>"
        "<label for='cookies'>Option 2: Paste Cookie header / Copy as cURL / cookies.txt</label>"
        "<textarea id='cookies' name='cookies' required placeholder='Cookie: SAPISID=...; ...'></textarea>"
        "<div class='tip'>Sent directly to your 3DS over your home Wi-Fi. Never leaves your local network.</div>"
        "<button type='submit'>Connect to 3DS / 2DS</button>"
        "</form>"
        "<script>"
        "document.getElementById('file').addEventListener('change',function(e){"
        "var f=e.target.files[0];if(!f)return;"
        "var r=new FileReader();r.onload=function(){document.getElementById('cookies').value=r.result;};"
        "r.readAsText(f);});"
        "</script></div></body></html>";
}

std::string buildSuccessPage() {
    return "<!doctype html><html><head><meta charset='utf-8'>"
           "<meta name='viewport' content='width=device-width,initial-scale=1'>"
           "<title>YTM-3DS Connected</title>"
           "<style>body{font-family:-apple-system,Segoe UI,sans-serif;background:#e8f7ee;color:#0d3b22;padding:24px;}"
           ".card{max-width:440px;margin:30px auto;background:#fff;border:1px solid #4caf73;border-radius:10px;padding:22px;text-align:center;}"
           "h1{margin:0 0 8px;color:#0c7a36;}</style></head><body><div class='card'>"
           "<h1>Connected!</h1>"
           "<p>Your YouTube Music account is saved on your 3DS / 2DS. You can close this tab.</p>"
           "</div></body></html>";
}

} // namespace

LoginPortal::~LoginPortal() {
    stop();
}

bool LoginPortal::start(uint16_t port) {
    stop();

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

    int pinNum = 1000 + (rand() % 9000);
    char pinBuf[8]{};
    snprintf(pinBuf, sizeof(pinBuf), "%04d", pinNum);

    m_listenFd = fd;
    m_port = port;
    m_url = std::string("http://") + ipBuf + ":" + std::to_string(port);
    m_pin = pinBuf;
    return true;
}

void LoginPortal::stop() {
    if (m_listenFd >= 0) {
        close(m_listenFd);
        m_listenFd = -1;
    }
    m_url.clear();
    m_pin.clear();
}

LoginPortalEvent LoginPortal::poll(std::string* outMessage) {
    if (m_listenFd < 0) return LoginPortalEvent::None;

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

        std::string msg;
        bool signedIn = false;
        handleClient(clientFd, msg, signedIn);
        gracefulClose(clientFd);

        if (outMessage && !msg.empty()) *outMessage = msg;
        if (signedIn) {
            stop();
            return LoginPortalEvent::SignedIn;
        }
        if (!msg.empty()) {
            lastEvent = LoginPortalEvent::Error;
        }
    }
    return lastEvent;
}

bool LoginPortal::handleClient(int clientFd, std::string& outMsg, bool& outSignedIn) {
    std::string req;
    req.reserve(4096);
    char buf[2048];
    size_t contentLength = 0;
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
            // If a browser opened a speculative preconnect socket without sending data, don't stall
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
                // Parse Content-Length (case-insensitive)
                size_t p = 0;
                while (p < hdrs.size()) {
                    size_t nl = hdrs.find("\r\n", p);
                    std::string line = (nl == std::string::npos) ? hdrs.substr(p) : hdrs.substr(p, nl - p);
                    if (line.size() > 15 && strncasecmp(line.c_str(), "Content-Length:", 15) == 0) {
                        long cl = std::strtol(line.c_str() + 15, nullptr, 10);
                        if (cl > 0 && static_cast<size_t>(cl) <= kMaxHttpReqBytes) {
                            contentLength = static_cast<size_t>(cl);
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

    if (req.empty()) {
        return false;
    }

    if (req.rfind("GET /favicon.ico", 0) == 0) {
        sendNoContent(clientFd);
        return true;
    }

    if (req.rfind("GET ", 0) == 0) {
        sendHttpResponse(clientFd, 200, "OK", buildLoginPage(""));
        return true;
    }

    if (req.rfind("POST /login", 0) == 0 && headerEnd != std::string::npos) {
        std::string body = req.substr(headerEnd + 4);
        std::string submittedPin = extractFormField(body, "pin");
        std::string cookiesText = extractFormField(body, "cookies");

        if (submittedPin != m_pin) {
            sendHttpResponse(clientFd, 403, "Forbidden", buildLoginPage("Incorrect PIN. Check the 4-digit PIN on your 3DS / 2DS."));
            outMsg = "Portal: wrong PIN entered";
            return false;
        }

        SdLibrary::ensureDirectories();
        std::string err;
        if (YtmAuth::saveAndLoadRaw(cookiesText, &err)) {
            sendHttpResponse(clientFd, 200, "OK", buildSuccessPage());
            outMsg = "Signed in via Wi-Fi portal!";
            outSignedIn = true;
            return true;
        } else {
            sendHttpResponse(clientFd, 400, "Bad Request", buildLoginPage(err.empty() ? "Invalid cookies." : err));
            outMsg = "Portal: " + (err.empty() ? "invalid cookies" : err);
            return false;
        }
    }

    sendHttpResponse(clientFd, 404, "Not Found", "<html><body>Not Found</body></html>");
    return false;
}

} // namespace ytm

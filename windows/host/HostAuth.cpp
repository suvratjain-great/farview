#include <winsock2.h>
#include "HostInternal.h"
#include "NetPolicy.h"
#include "WinFs.h"
#include "net/HostPolicy.h"
#include <ws2tcpip.h>
#include <array>
#include <iphlpapi.h>
#include <tlhelp32.h>
#include <winsvc.h>
#include <algorithm>
#include <cctype>
#include <vector>

namespace tv::host_detail {
using Clock = std::chrono::steady_clock;

static std::string trim(std::string s) {
    auto start = s.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return {};
    return s.substr(start, s.find_last_not_of(" \t\r\n") - start + 1);
}
static std::string toLowerCopy(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string peerIP(const Req& req) {
    auto chain = req.get_header_value("X-Forwarded-For");
    auto pos = chain.find_last_of(',');
    if (pos != std::string::npos) chain.erase(0, pos + 1);
    return trim(chain);
}
std::string directPeerIP(const Req& req) {
    return req.remote_addr.empty() ? "unknown" : req.remote_addr;
}
static bool extractDirectCookie(const Req& req, std::string& out) {
    if (!req.has_header("Cookie")) return false;
    std::string header = req.get_header_value("Cookie");
    size_t pos = 0;
    while (pos <= header.size()) {
        size_t semi = header.find(';', pos);
        std::string part = trim(header.substr(pos, semi == std::string::npos ? std::string::npos : semi - pos));
        auto eq = part.find('=');
        if (eq != std::string::npos && part.substr(0, eq) == "tr_direct") {
            out = part.substr(eq + 1);
            return true;
        }
        if (semi == std::string::npos) break;
        pos = semi + 1;
    }
    return false;
}
bool isDirectCookieValid(const Req& req, const std::string& token) {
    if (token.empty()) return false;
    std::string val;
    return extractDirectCookie(req, val) && constantTimeEqual(val, token);
}

namespace {
void replyAuthError(Res& res, std::string_view msg, int status, int retryAfter = 0) {
    if (retryAfter > 0) res.set_header("Retry-After", std::to_string(retryAfter));
    auto doc = MutJsonDoc::object();
    doc.root().set("error", msg).set("authRequired", true);
    reply(res, doc, status);
}
bool originMatches(const std::string& actual, const std::string& expected) {
    return !actual.empty() && toLowerCopy(actual) == toLowerCopy(expected);
}
std::string makeDirectCookie(const std::string& token, bool secure) {
    std::string c = "tr_direct=" + token + "; HttpOnly; SameSite=Lax; Path=/; Max-Age=31536000";
    if (secure) c += "; Secure";
    return c;
}
std::string makeClearDirectCookie(bool secure) {
    std::string c = "tr_direct=; HttpOnly; SameSite=Lax; Path=/; Max-Age=0";
    if (secure) c += "; Secure";
    return c;
}
bool isLoopbackPeerSystemTailscaled(int clientPort, int serverPort) {
    if (clientPort <= 0 || clientPort > 65535 || serverPort <= 0 || serverPort > 65535) return false;
    ULONG size = 0;
    if (GetExtendedTcpTable(nullptr, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_CONNECTIONS, 0) !=
            ERROR_INSUFFICIENT_BUFFER ||
        size == 0) {
        return false;
    }
    std::vector<BYTE> buf(size);
    if (GetExtendedTcpTable(buf.data(), &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_CONNECTIONS, 0) != NO_ERROR) {
        return false;
    }
    const auto* table = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(buf.data());
    const DWORD loopbackNet = htonl(INADDR_LOOPBACK);
    const u_short clientPortNet = htons(static_cast<u_short>(clientPort));
    const u_short serverPortNet = htons(static_cast<u_short>(serverPort));
    DWORD peerPid = 0;
    for (DWORD i = 0; i < table->dwNumEntries; ++i) {
        const auto& row = table->table[i];
        if (row.dwLocalAddr == loopbackNet && row.dwRemoteAddr == loopbackNet &&
            static_cast<u_short>(row.dwLocalPort) == clientPortNet &&
            static_cast<u_short>(row.dwRemotePort) == serverPortNet) {
            peerPid = row.dwOwningPid;
            break;
        }
    }
    if (peerPid == 0) return false;

    // Query SCM for the running Tailscale service PID first.
    DWORD servicePid = 0;
    if (SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)) {
        if (SC_HANDLE svc = OpenServiceW(scm, L"Tailscale", SERVICE_QUERY_STATUS)) {
            SERVICE_STATUS_PROCESS ssp{};
            DWORD needed = 0;
            if (QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp),
                                     sizeof(ssp), &needed) &&
                ssp.dwCurrentState == SERVICE_RUNNING && ssp.dwProcessId != 0) {
                servicePid = ssp.dwProcessId;
            }
            CloseServiceHandle(svc);
        }
        CloseServiceHandle(scm);
    }
    if (servicePid != 0 && servicePid == peerPid) return true;

    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, peerPid);
    if (!proc) {
        // Match LocalSystem tailscaled.exe child workers of the SCM service PID.
        if (GetLastError() != ERROR_ACCESS_DENIED || servicePid == 0) return false;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE) return false;
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        bool matchedSubproc = false;
        if (Process32FirstW(snap, &pe)) {
            do {
                if (pe.th32ProcessID == peerPid) {
                    matchedSubproc = (pe.th32ParentProcessID == servicePid &&
                                      _wcsicmp(pe.szExeFile, L"tailscaled.exe") == 0);
                    break;
                }
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
        return matchedSubproc;
    }
    wchar_t imgBuf[MAX_PATH]{};
    DWORD imgLen = ARRAYSIZE(imgBuf);
    bool imageOk = false;
    if (QueryFullProcessImageNameW(proc, 0, imgBuf, &imgLen)) {
        auto imgName = fs::filename(std::wstring_view(imgBuf, imgLen));
        imageOk = (_wcsicmp(imgName.c_str(), L"tailscaled.exe") == 0);
    }
    bool isSystem = false;
    if (imageOk) {
        HANDLE tok = nullptr;
        if (OpenProcessToken(proc, TOKEN_QUERY, &tok)) {
            DWORD tokSize = 0;
            GetTokenInformation(tok, TokenUser, nullptr, 0, &tokSize);
            if (tokSize > 0) {
                std::vector<BYTE> tokBuf(tokSize);
                if (GetTokenInformation(tok, TokenUser, tokBuf.data(), tokSize, &tokSize)) {
                    const auto* user = reinterpret_cast<const TOKEN_USER*>(tokBuf.data());
                    isSystem = user->User.Sid && IsWellKnownSid(user->User.Sid, WinLocalSystemSid);
                }
            }
            CloseHandle(tok);
        }
    }
    CloseHandle(proc);
    return imageOk && isSystem;
}

// Whether `text` is loopback or an address of one of this machine's adapters.
// Anything that cannot be determined counts as this machine: the answer only
// ever takes rights away.
bool isThisMachine(std::string_view text) {
    if (const auto zone = text.find('%'); zone != std::string_view::npos) text = text.substr(0, zone);
    const std::string address(text);
    std::array<uint8_t, 16> wanted{};
    int family = AF_INET;
    if (inet_pton(AF_INET, address.c_str(), wanted.data()) != 1) {
        family = AF_INET6;
        if (inet_pton(AF_INET6, address.c_str(), wanted.data()) != 1) return true;
        if (IN6_IS_ADDR_V4MAPPED(reinterpret_cast<const IN6_ADDR*>(wanted.data()))) {
            family = AF_INET;
            std::memcpy(wanted.data(), wanted.data() + 12, 4);
        }
    }
    const size_t length = family == AF_INET ? 4 : 16;
    if (family == AF_INET && wanted[0] == 127) return true;
    if (family == AF_INET6 && IN6_IS_ADDR_LOOPBACK(reinterpret_cast<const IN6_ADDR*>(wanted.data()))) return true;
    ULONG size = 32 * 1024;
    std::vector<uint8_t> buffer;
    ULONG result = ERROR_BUFFER_OVERFLOW;
    for (int i = 0; i < 4 && result == ERROR_BUFFER_OVERFLOW; ++i) {
        buffer.resize(size);
        result = GetAdaptersAddresses(AF_UNSPEC,
                                      GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                      nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &size);
    }
    if (result != ERROR_SUCCESS) return true;
    for (auto* adapter = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()); adapter; adapter = adapter->Next) {
        for (auto* entry = adapter->FirstUnicastAddress; entry; entry = entry->Next) {
            const sockaddr* sa = entry->Address.lpSockaddr;
            if (!sa || sa->sa_family != family) continue;
            const void* bytes = family == AF_INET
                ? static_cast<const void*>(&reinterpret_cast<const sockaddr_in*>(sa)->sin_addr)
                : static_cast<const void*>(&reinterpret_cast<const sockaddr_in6*>(sa)->sin6_addr);
            if (std::memcmp(bytes, wanted.data(), length) == 0) return true;
        }
    }
    return false;
}

bool checkBodyLimit(const Req& r, Res& res) {
    if (r.method == "GET" || r.method == "HEAD" || r.path == "/api/files/upload") return true;
    if (r.has_header("Transfer-Encoding") && !trim(r.get_header_value("Transfer-Encoding")).empty()) {
        replyError(res, "Chunked transfer encoding is not supported on this endpoint", 411);
        return false;
    }
    const size_t limit = r.path == "/api/clipboard" ? (4 * 1024 * 1024) : (512 * 1024);
    if (r.contentLength > limit) {
        replyError(res, "Request body too large", 413);
        return false;
    }
    return true;
}

enum class DirectAuthResult { Wrong, Ok, RateLimited };

DirectAuthResult attemptDirectTokenAuth(std::mutex& mutex, const DirectConfig& directCfg,
                                        AuthRateLimiter& authFailures, const std::string& peer,
                                        const std::string& candidate, int& retryAfterOut,
                                        std::string& matchedTokenOut) {
    std::lock_guard lock(mutex);
    const auto now = Clock::now();
    retryAfterOut = authFailures.retryAfter(peer, now);
    if (retryAfterOut > 0) return DirectAuthResult::RateLimited;
    if (directTokenMatches(candidate, directCfg.token)) {
        authFailures.recordSuccess(peer);
        matchedTokenOut = directCfg.token;
        return DirectAuthResult::Ok;
    }
    authFailures.recordFailure(peer, now);
    return DirectAuthResult::Wrong;
}
} // namespace

void registerTailnetAuth(http::Server& server, HostState& state) {
    server.set_pre_routing_handler([&state](const Req& r, Res& res) {
        bool hostLocal = state.local(r);
        auto host = r.get_header_value("Host");
        bool allowed = hostLocal;
        bool fromSelf = false;  // Through this machine's own tailnet address.
        std::string client;  // Empty for the local tray and panel.
        if (!allowed && !state.test && !r.has_header("Tailscale-Funnel-Request")) {
            const bool proxyOk = state.tailscaleProxyVerifier
                ? state.tailscaleProxyVerifier(r.remote_port, state.port)
                : isLoopbackPeerSystemTailscaled(r.remote_port, state.port);
            if (proxyOk) {
                std::lock_guard lock(state.mutex);
                if (host == state.net.authority && !host.empty()) {
                    auto ip = peerIP(r);
                    if (!ip.empty()) {
                        client = ip;
                        if (std::find(state.net.selfIps.begin(), state.net.selfIps.end(), ip) != state.net.selfIps.end()) {
                            allowed = true;
                            fromSelf = true;
                        } else {
                            for (const auto& p : state.net.peers)
                                if (std::find(p.ips.begin(), p.ips.end(), ip) != p.ips.end()) {allowed = true; break;}
                        }
                    }
                }
            }
        }
        if (!allowed || r.has_header("Tailscale-Funnel-Request") ||
            (r.method != "GET" && r.method != "HEAD" && r.get_header_value("Origin") != (hostLocal ? "http://" : "https://") + host)) {
            replyError(res, "Private same-origin connection required", 403);
            return http::Server::HandlerResponse::Handled;
        }
        // A program running as the user here holds the local key and can use the
        // machine's tailnet address. Neither may reach the desktop.
        if (state.enforceAccessPolicy) {
            if (hostLocal && !policy::localKeyMayUse(r.method, r.path)) {
                replyError(res, "The local management key cannot control this computer.", 403);
                return http::Server::HandlerResponse::Handled;
            }
            if (fromSelf && !policy::thisMachineMayUse(r.method, r.path)) {
                replyError(res, "Open TailRemote from another tailnet device", 403);
                return http::Server::HandlerResponse::Handled;
            }
        }
        if (!checkBodyLimit(r, res)) {
            return http::Server::HandlerResponse::Handled;
        }
        res.authorized = true;
        res.client = client;
        return http::Server::HandlerResponse::Unhandled;
    });
}

void registerDirectAuth(http::Server& srv, HostState& state) {
    auto& mutex = state.mutex;
    auto& directCfg = state.directCfg;
    auto& authFailures = state.authFailures;
    srv.set_pre_routing_handler([&](const Req& r, Res& res) {
        // The listener is unencrypted: never serve a public address.
        if (!net::isPrivatePeerAddress(r.remote_addr)) {
            replyError(res, "Direct Network is only available on private networks.", 403);
            return http::Server::HandlerResponse::Handled;
        }
        DirectConfig cfgCopy;
        {
            std::lock_guard lock(mutex);
            cfgCopy = directCfg;
        }
        if (!cfgCopy.enabled || cfgCopy.token.empty()) {
            replyError(res, "Direct Network is disabled.", 403);
            return http::Server::HandlerResponse::Handled;
        }
        auto host = r.get_header_value("Host");
        if (r.has_header("Tailscale-Funnel-Request") || host.empty()) {
            replyError(res, "Direct connection required.", 403);
            return http::Server::HandlerResponse::Handled;
        }
        const bool isHTTPS = false;
        const std::string origin = "http://" + host;
        const std::string peer = directPeerIP(r);
        // Signing in from this machine is harmless; controlling it is not.
        if (state.enforceAccessPolicy && !policy::thisMachineMayUse(r.method, r.path) &&
            !(r.method == "POST" && r.path == "/api/auth") &&
            (state.ownAddress ? state.ownAddress(r.remote_addr) : isThisMachine(r.remote_addr))) {
            replyError(res, "Open TailRemote from another device", 403);
            return http::Server::HandlerResponse::Handled;
        }

        if (r.method == "GET" && (r.path.starts_with("/T/") || r.path.starts_with("/t/"))) {
            const std::string pathToken = r.path.substr(3);
            if (!pathToken.empty() && pathToken.find('/') == std::string::npos) {
                int retryAfter = 0;
                std::string matchedToken;
                const auto outcome =
                    attemptDirectTokenAuth(mutex, directCfg, authFailures, peer, pathToken, retryAfter, matchedToken);
                if (outcome == DirectAuthResult::RateLimited) {
                    replyAuthError(res, "Too many failed attempts. Try again in a minute.", 429, retryAfter);
                    return http::Server::HandlerResponse::Handled;
                }
                res.status = 302;
                res.set_header("Location", "/");
                res.set_header("Cache-Control", "no-store");
                res.set_header("X-Frame-Options", "DENY");
                res.set_header("X-Content-Type-Options", "nosniff");
                if (outcome == DirectAuthResult::Ok) {
                    res.set_header("Referrer-Policy", "no-referrer");
                    res.set_header("Set-Cookie", makeDirectCookie(matchedToken, isHTTPS));
                }
                res.set_content("", "text/plain");
                return http::Server::HandlerResponse::Handled;
            }
        }

        if (r.method == "GET" && !r.path.starts_with("/api/") && r.has_param("token")) {
            int retryAfter = 0;
            std::string matchedToken;
            const auto outcome = attemptDirectTokenAuth(mutex, directCfg, authFailures, peer,
                                                        r.get_param_value("token"), retryAfter, matchedToken);
            if (outcome == DirectAuthResult::RateLimited) {
                replyAuthError(res, "Too many failed attempts. Try again in a minute.", 429, retryAfter);
                return http::Server::HandlerResponse::Handled;
            }
            if (outcome == DirectAuthResult::Ok) {
                if (r.path == "/" || r.path == "/index.html" || r.path.starts_with("/display/")) {
                    res.set_header("Cache-Control", "no-store");
                    res.set_header("Set-Cookie", makeDirectCookie(matchedToken, isHTTPS));
                    res.set_header("Referrer-Policy", "no-referrer");
                    return http::Server::HandlerResponse::Unhandled;
                }
                std::string safeLoc = "/";
                if (r.path.size() > 1 && r.path.starts_with("/") && !r.path.starts_with("//") &&
                    r.path.find('\\') == std::string::npos) {
                    safeLoc = r.path;
                }
                res.status = 302;
                res.set_header("Location", safeLoc);
                res.set_header("Cache-Control", "no-store");
                res.set_header("Set-Cookie", makeDirectCookie(matchedToken, isHTTPS));
                res.set_header("X-Frame-Options", "DENY");
                res.set_content("", "text/plain");
                return http::Server::HandlerResponse::Handled;
            }
        }

        if (r.path == "/api/auth" && r.method == "POST") {
            if (!originMatches(r.get_header_value("Origin"), origin)) {
                replyError(res, "Open this action from TailRemote.", 403);
                return http::Server::HandlerResponse::Handled;
            }
            if (!checkBodyLimit(r, res)) {
                return http::Server::HandlerResponse::Handled;
            }
            return http::Server::HandlerResponse::Unhandled;
        }

        if (r.path == "/api/direct" || r.path == "/api/settings" || r.path == "/api/peers") {
            replyError(res, "Local access required.", 403);
            return http::Server::HandlerResponse::Handled;
        }

        bool cookieAuth = false;
        std::string cookieVal;
        if (extractDirectCookie(r, cookieVal)) {
            int retryAfter = 0;
            bool invalidCookie = false;
            {
                std::lock_guard lock(mutex);
                const auto now = Clock::now();
                retryAfter = authFailures.retryAfter(peer, now);
                if (retryAfter == 0) {
                    if (!directCfg.token.empty() && constantTimeEqual(cookieVal, directCfg.token)) {
                        cookieAuth = true;
                        authFailures.trust(peer);
                    } else {
                        invalidCookie = true;
                        authFailures.recordFailure(peer, now);
                        retryAfter = authFailures.retryAfter(peer, now);
                    }
                }
            }
            if (invalidCookie) {
                res.set_header("Set-Cookie", makeClearDirectCookie(isHTTPS));
            }
            if (retryAfter > 0) {
                replyAuthError(res, "Too many failed attempts. Try again in a minute.", 429, retryAfter);
                return http::Server::HandlerResponse::Handled;
            }
        }

        if (cookieAuth) {
            res.authorized = true;
            res.client = peer;
        }

        if (r.path.starts_with("/api/")) {
            if (!cookieAuth) {
                replyAuthError(res, "Authentication required.", 401);
                return http::Server::HandlerResponse::Handled;
            }
            if (r.method != "GET" && r.method != "HEAD") {
                if (!originMatches(r.get_header_value("Origin"), origin)) {
                    replyError(res, "Open this action from TailRemote.", 403);
                    return http::Server::HandlerResponse::Handled;
                }
                if (!checkBodyLimit(r, res)) {
                    return http::Server::HandlerResponse::Handled;
                }
            }
        }
        return http::Server::HandlerResponse::Unhandled;
    });

    srv.Post("/api/auth", [&](const Req& r, Res& res) {
        const std::string peer = directPeerIP(r);
        std::string candidate;
        const bool validBody = policy::readTokenBody(r.body, candidate);
        if (!validBody) {
            int retryAfter = 0;
            {
                std::lock_guard lock(mutex);
                retryAfter = authFailures.retryAfter(peer, Clock::now());
            }
            if (retryAfter > 0) {
                replyAuthError(res, "Too many failed attempts. Try again in a minute.", 429, retryAfter);
                return;
            }
            replyAuthError(res, "Enter the passcode to connect.", 400);
            return;
        }
        int retryAfter = 0;
        std::string matchedToken;
        const auto outcome = attemptDirectTokenAuth(mutex, directCfg, authFailures, peer, trim(candidate),
                                                    retryAfter, matchedToken);
        if (outcome == DirectAuthResult::RateLimited) {
            replyAuthError(res, "Too many failed attempts. Try again in a minute.", 429, retryAfter);
            return;
        }
        if (outcome == DirectAuthResult::Wrong) {
            replyAuthError(res, "Incorrect passcode.", 401);
            return;
        }
        res.set_header("Set-Cookie", makeDirectCookie(matchedToken, false));
        auto okDoc = MutJsonDoc::object();
        okDoc.root().set("ok", true);
        reply(res, okDoc, 200);
    });
}

void expireAuthFailures(HostState& state) {
    std::lock_guard lock(state.mutex);
    state.authFailures.expire(Clock::now());
}
} // namespace tv::host_detail

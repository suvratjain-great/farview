#pragma once
// Decisions the privileged host makes about requests and about its network
// process. No Windows headers: unit-tested on any platform.
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace tv::policy {

// --------------------------------------------------------- Who may ask what
//
// The host of the Remote Unlock service runs as SYSTEM and can drive the lock
// screen and UAC prompts. A program running as the logged-in user can reach it
// from this same machine: with the local management key it can read, through
// the machine's own tailnet address, or through the Direct Network listener.
// None of those paths may reach the desktop.

// The local tray, panel and CLI (they hold the local key): management only.
// No screen, input, clipboard, drop or file routes. A drop or paste is a
// synthetic click and keystroke at a chosen point, made with the host's rights.
inline bool localKeyMayUse(std::string_view method, std::string_view path) {
    if (!path.starts_with("/api/")) return method == "GET" || method == "HEAD";
    const bool read = method == "GET" || method == "HEAD";
    const bool displayId = path.starts_with("/api/displays/") && path.find('/', 14) == std::string_view::npos;
    if (read)
        return path == "/api/status" || path == "/api/device" || path == "/api/peers" ||
               path == "/api/control-state" || path == "/api/displays" || displayId;
    if (method == "POST")
        return path == "/api/settings" || path == "/api/direct" || path == "/api/wake" || path == "/api/displays";
    return method == "DELETE" && displayId;
}

// A viewer connecting from this machine itself (its own tailnet or LAN
// address): it may look at status, not control. The same list as the Linux host.
inline bool thisMachineMayUse(std::string_view method, std::string_view path) {
    if (!path.starts_with("/api/")) return method == "GET" || method == "HEAD";
    if (method == "POST") return path == "/api/wake";
    if (method != "GET" && method != "HEAD") return false;
    return path == "/api/device" || path == "/api/status" || path == "/api/peers" || path == "/api/displays" ||
           path == "/api/control-state";
}

// ------------------------------------------------------ Signing in to LAN mode

// POST /api/auth is the one body the host reads before knowing who sent it, so
// it is not given to the general JSON parser: exactly {"token":"..."}, with no
// escapes and nothing else.
inline bool readTokenBody(std::string_view body, std::string& token) {
    size_t i = 0;
    auto space = [&] {
        while (i < body.size() && (body[i] == ' ' || body[i] == '\t' || body[i] == '\r' || body[i] == '\n')) ++i;
    };
    auto expect = [&](std::string_view text) {
        space();
        if (body.substr(i, text.size()) != text) return false;
        i += text.size();
        return true;
    };
    if (body.size() > 1024 || !expect("{") || !expect("\"token\"") || !expect(":") || !expect("\"")) return false;
    const size_t begin = i;
    while (i < body.size() && body[i] != '"') {
        const auto c = static_cast<unsigned char>(body[i]);
        if (c == '\\' || c < 32) return false;
        ++i;
    }
    const size_t end = i;
    if (end - begin > 512 || !expect("\"") || !expect("}")) return false;
    space();
    if (i != body.size()) return false;
    token.assign(body.substr(begin, end - begin));
    return true;
}

// ------------------------------------------------------- The sandbox's token

inline constexpr uint32_t kIntegrityLow = 0x1000;

struct TokenFacts {
    std::string userSid;
    uint32_t integrity = 0xFFFFFFFF;
    bool queried = false;             // Every query below succeeded.
    bool systemSidEnabled = false;    // S-1-5-18 as user or enabled group.
    bool adminsEnabled = false;       // S-1-5-32-544 enabled and not deny-only.
    std::vector<std::string> privileges;  // Every privilege present, enabled or not.
};

inline constexpr std::string_view kLocalSystemSid = "S-1-5-18";
inline constexpr std::string_view kLocalServiceSid = "S-1-5-19";

// Why a token is unfit to parse network bytes; empty when it is fit. A service
// host also requires the LocalService account.
inline std::string tokenProblem(const TokenFacts& t, bool hostIsSystem) {
    if (!t.queried) return "the token could not be inspected";
    if (t.userSid == kLocalSystemSid || t.systemSidEnabled) return "the token is SYSTEM";
    if (hostIsSystem && t.userSid != kLocalServiceSid) return "the token is not the LocalService account";
    if (t.adminsEnabled) return "the token has Administrators enabled";
    for (const auto& p : t.privileges)
        if (p != "SeChangeNotifyPrivilege") return "the token holds " + p;
    if (t.integrity > kIntegrityLow) return "the token is above low integrity";
    return {};
}

}  // namespace tv::policy

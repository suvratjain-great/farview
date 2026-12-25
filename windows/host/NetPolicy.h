#pragma once
// Pure network-address policy shared by the Direct Network listener and the
// Windows Firewall rules. No Windows headers: unit-tested on any platform.
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tv::net {

// Strict dotted-quad parser: four decimal octets, nothing else.
inline std::optional<uint32_t> parseIPv4(std::string_view text) {
    uint32_t value = 0;
    size_t pos = 0;
    for (int part = 0; part < 4; ++part) {
        if (part) {
            if (pos >= text.size() || text[pos] != '.') return std::nullopt;
            ++pos;
        }
        uint32_t octet = 0;
        size_t digits = 0;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9' && digits < 3) {
            octet = octet * 10 + uint32_t(text[pos++] - '0');
            ++digits;
        }
        if (!digits || octet > 255) return std::nullopt;
        value = (value << 8) | octet;
    }
    if (pos != text.size()) return std::nullopt;
    return value;
}

inline bool inPrefix(uint32_t address, uint32_t network, int bits) {
    const uint32_t mask = bits <= 0 ? 0u : (bits >= 32 ? ~0u : ~0u << (32 - bits));
    return (address & mask) == (network & mask);
}

// Loopback, RFC 1918, link-local, and CGNAT (100.64/10, used by Tailscale and
// other overlay VPNs).
inline bool isPrivateIPv4(uint32_t ip) {
    return inPrefix(ip, 0x7F000000u, 8) ||   // 127.0.0.0/8
           inPrefix(ip, 0x0A000000u, 8) ||   // 10.0.0.0/8
           inPrefix(ip, 0xAC100000u, 12) ||  // 172.16.0.0/12
           inPrefix(ip, 0xC0A80000u, 16) ||  // 192.168.0.0/16
           inPrefix(ip, 0xA9FE0000u, 16) ||  // 169.254.0.0/16
           inPrefix(ip, 0x64400000u, 10);    // 100.64.0.0/10
}

// Whether a numeric peer address (as printed by getnameinfo) may talk to the
// unencrypted Direct Network listener. Anything unrecognised is refused.
inline bool isPrivatePeerAddress(std::string_view text) {
    if (const auto v4 = parseIPv4(text)) return isPrivateIPv4(*v4);
    if (const auto zone = text.find('%'); zone != std::string_view::npos) text = text.substr(0, zone);
    if (text == "::1") return true;
    const auto colon = text.find(':');
    if (colon == std::string_view::npos) return false;
    if (colon == 0) {
        // Only the IPv4-mapped form ::ffff:a.b.c.d is accepted here.
        if (text.size() < 8 || text.substr(0, 2) != "::") return false;
        const auto tag = text.substr(2, 5);
        for (int i = 0; i < 4; ++i)
            if (tag[i] != 'f' && tag[i] != 'F') return false;
        if (tag[4] != ':') return false;
        const auto v4 = parseIPv4(text.substr(7));
        return v4 && isPrivateIPv4(*v4);
    }
    if (colon != 4) return false;  // fc00::/7 and fe80::/10 always print four digits.
    uint32_t first = 0;
    for (char c : text.substr(0, 4)) {
        int digit = c >= '0' && c <= '9'   ? c - '0'
                    : c >= 'a' && c <= 'f' ? c - 'a' + 10
                    : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                           : -1;
        if (digit < 0) return false;
        first = (first << 4) | uint32_t(digit);
    }
    return (first & 0xFE00u) == 0xFC00u || (first & 0xFFC0u) == 0xFE80u;
}

// Tailscale's address ranges, in the syntax INetFwRule accepts.
inline constexpr const char* kTailscaleRanges = "100.64.0.0/10,fd7a:115c:a1e0::/48";

namespace detail {
// "a.b.c.d/m.m.m.m", "a.b.c.d/nn" and a bare address all become "a.b.c.d/nn".
inline std::string canonicalAddressEntry(std::string_view entry) {
    std::string text;
    text.reserve(entry.size());
    for (char c : entry) {
        if (c == ' ' || c == '\t') continue;
        text.push_back((c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c);
    }
    const auto slash = text.find('/');
    const std::string_view address = std::string_view(text).substr(0, slash);
    const std::string_view suffix =
        slash == std::string::npos ? std::string_view{} : std::string_view(text).substr(slash + 1);
    if (parseIPv4(address)) {
        if (slash == std::string::npos) return std::string(address) + "/32";
        if (const auto mask = parseIPv4(suffix)) {
            int bits = 0;
            uint32_t m = *mask;
            while (m & 0x80000000u) {
                ++bits;
                m <<= 1;
            }
            if (m) return text;  // Non-contiguous mask: never equal to a prefix.
            return std::string(address) + "/" + std::to_string(bits);
        }
    }
    return text;
}

inline std::vector<std::string> canonicalAddressList(std::string_view list) {
    std::vector<std::string> entries;
    while (!list.empty()) {
        const auto comma = list.find(',');
        auto entry = canonicalAddressEntry(list.substr(0, comma));
        if (!entry.empty()) entries.push_back(std::move(entry));
        if (comma == std::string_view::npos) break;
        list.remove_prefix(comma + 1);
    }
    std::sort(entries.begin(), entries.end());
    entries.erase(std::unique(entries.begin(), entries.end()), entries.end());
    return entries;
}
}  // namespace detail

// Whether the address list Windows reports for a rule is the one we asked for.
// Windows rewrites CIDR prefixes as dotted masks; anything else must be exact,
// so a broadened rule is never accepted.
inline bool firewallAddressesMatch(std::string_view reported, std::string_view expected) {
    const auto a = detail::canonicalAddressList(reported);
    return !a.empty() && a == detail::canonicalAddressList(expected);
}

}  // namespace tv::net

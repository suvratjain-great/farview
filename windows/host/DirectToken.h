#pragma once
// Direct Network access token: format, comparison and share links.
// No Windows headers: unit-tested on any platform.
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace tv {

// Generated tokens are Crockford base32 (no I, L, O, U): 26 characters carry
// 130 random bits and stay valid in QR alphanumeric mode.
inline constexpr char kDirectTokenAlphabet[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
inline constexpr size_t kDirectTokenLen = 26;

inline bool isGeneratedDirectToken(std::string_view token) {
    if (token.size() != kDirectTokenLen) return false;
    for (char c : token)
        if (std::string_view(kDirectTokenAlphabet).find(c) == std::string_view::npos) return false;
    return true;
}

// Tokens read from settings must carry at least 128 bits: a generated token, or
// 32+ URL-safe characters. The former 6-character passcodes do not qualify.
inline bool isAcceptableDirectToken(std::string_view token) {
    if (isGeneratedDirectToken(token)) return true;
    if (token.size() < 32 || token.size() > 256) return false;
    for (char c : token) {
        const bool safe = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                          c == '-' || c == '_';
        if (!safe) return false;
    }
    return true;
}

inline std::string encodeDirectToken(const uint8_t (&random)[kDirectTokenLen]) {
    std::string out;
    out.reserve(kDirectTokenLen);
    // 256 is a multiple of 32, so masking a uniform byte stays uniform.
    for (uint8_t b : random) out.push_back(kDirectTokenAlphabet[b & 31]);
    return out;
}

// Forgive what a person may do when retyping a generated token.
inline std::string normalizeDirectCandidate(std::string_view candidate) {
    std::string out;
    out.reserve(candidate.size());
    for (unsigned char raw : candidate) {
        if (raw == ' ' || raw == '\t' || raw == '\r' || raw == '\n' || raw == '-') continue;
        unsigned char c = raw;
        if (c >= 'a' && c <= 'z') c = static_cast<unsigned char>(c - 32);
        if (c == 'O') c = '0';
        else if (c == 'I' || c == 'L') c = '1';
        out.push_back(static_cast<char>(c));
    }
    return out;
}

inline bool constantTimeEqual(std::string_view a, std::string_view b) {
    if (a.empty() || a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i)
        diff |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]);
    return diff == 0;
}

inline bool directTokenMatches(std::string_view candidate, std::string_view expected) {
    if (isGeneratedDirectToken(expected))
        return constantTimeEqual(normalizeDirectCandidate(candidate), expected);
    return constantTimeEqual(candidate, expected);
}

inline std::string directBaseURL(const std::string& ip, uint16_t port) {
    return "http://" + ip + ":" + std::to_string(port);
}

inline std::string directShareURL(const std::string& ip, uint16_t port, const std::string& token) {
    if (isGeneratedDirectToken(token)) return directBaseURL(ip, port) + "/t/" + token;
    return directBaseURL(ip, port) + "/?token=" + token;
}

// Upper case keeps the QR code in the denser alphanumeric mode.
inline std::string directQRURL(const std::string& ip, uint16_t port, const std::string& token) {
    if (isGeneratedDirectToken(token)) return "HTTP://" + ip + ":" + std::to_string(port) + "/T/" + token;
    return directShareURL(ip, port, token);
}

}  // namespace tv

#pragma once
// The protocol between the privileged host and its sandboxed network process:
// framing, a bounds-checked codec and the validation of everything that crosses
// it. No Windows headers: unit-tested and fuzzed on any platform
// (windows/tests/test_net_wire.cpp).
//
// The host treats the network process as hostile. Every decoder below refuses
// truncated, oversized or trailing data, and every string has an explicit limit.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tv::net {

// Frame: u32 payload length, u16 type, u16 zero, u32 id, payload (little endian).
inline constexpr size_t kFrameHeader = 12;

// Largest payload the host accepts from the network process.
inline constexpr size_t kMaxChannelFromNet = 160 * 1024;  // Request head or a body chunk.
inline constexpr size_t kMaxEventFromNet = 300 * 1024;    // A 256 KiB data channel message.
// Largest payload the network process accepts from the host.
inline constexpr size_t kMaxFromHost = 16 * 1024 * 1024;  // A video key frame or a response.

inline constexpr size_t kBodyChunk = 64 * 1024;
// Before the access unit in MediaVideo: codec, key frame, two zero bytes, the RTP
// timestamp and the host's clock in nanoseconds when it queued the frame.
inline constexpr size_t kVideoFrameHead = 16;
inline constexpr size_t kMaxFields = 256;  // Headers, and query parameters.
inline constexpr size_t kMaxFieldBytes = 64 * 1024;
inline constexpr size_t kMaxResponseBody = 8 * 1024 * 1024;
inline constexpr size_t kMaxSdp = 64 * 1024;
inline constexpr size_t kMaxAnswer = 32 * 1024;
inline constexpr size_t kMaxDataChannel = 256 * 1024;
inline constexpr size_t kMaxAudioPayload = 1200;
inline constexpr size_t kMaxHostIps = 16;
inline constexpr size_t kMaxChannels = 64;

enum class Msg : uint16_t {
    // Request channel, network process -> host. id: listener.
    ReqBegin = 1,
    ReqAdmitted,
    ReqBodyData,
    ReqBodyEnd,
    ReqAck,
    // Request channel, host -> network process.
    ResAdmit = 32,
    ResReadBody,
    ResBodyAck,
    ResStatic,
    ResHead,
    ResData,
    ResDataEnd,
    // Control pipe, host -> network process. id: listener or session.
    Listen = 64,
    Unlisten,
    RtcCreate,
    RtcCodec,
    RtcMain10,
    RtcTailnetOnly,
    RtcLimits,
    RtcOffer,
    RtcSend,
    RtcDestroy,
    // Media pipe, host -> network process. id: session.
    MediaClock = 96,
    MediaVideo,
    MediaAudio,
    // Event pipe, network process -> host.
    Hello = 128,
    Log,
    Listening,
    ChannelOpen,
    Created,
    Offered,
    Connected,
    Disconnected,
    Keyframe,
    Bitrate,
    DcOpen,
    DcMessage,
    Stats,
    Ping,
};

struct FrameHeader {
    uint32_t length = 0;
    Msg type{};
    uint32_t id = 0;
};

inline void store32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = uint8_t(v >> (8 * i));
}
inline uint32_t load32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

inline void encodeHeader(uint8_t (&out)[kFrameHeader], const FrameHeader& h) {
    store32(out, h.length);
    const auto type = static_cast<uint16_t>(h.type);
    out[4] = uint8_t(type);
    out[5] = uint8_t(type >> 8);
    out[6] = out[7] = 0;
    store32(out + 8, h.id);
}

// False for a reserved field that is not zero or a payload beyond `limit`.
inline bool decodeHeader(const uint8_t (&in)[kFrameHeader], size_t limit, FrameHeader& h) {
    h.length = load32(in);
    h.type = static_cast<Msg>(uint16_t(in[4] | in[5] << 8));
    h.id = load32(in + 8);
    return !in[6] && !in[7] && h.length <= limit;
}

class Writer {
public:
    void u8(uint8_t v) { out_.push_back(v); }
    void boolean(bool v) { u8(v ? 1 : 0); }
    void u16(uint16_t v) {
        u8(uint8_t(v));
        u8(uint8_t(v >> 8));
    }
    void u32(uint32_t v) {
        u16(uint16_t(v));
        u16(uint16_t(v >> 16));
    }
    void u64(uint64_t v) {
        u32(uint32_t(v));
        u32(uint32_t(v >> 32));
    }
    void bytes(const void* data, size_t len) {
        u32(uint32_t(len));
        const auto* p = static_cast<const uint8_t*>(data);
        if (len) out_.insert(out_.end(), p, p + len);
    }
    void str(std::string_view s) { bytes(s.data(), s.size()); }
    void reserve(size_t n) { out_.reserve(n); }
    const std::vector<uint8_t>& data() const { return out_; }
    std::vector<uint8_t> take() { return std::move(out_); }

private:
    std::vector<uint8_t> out_;
};

// Reads never go past the payload. After any failure every further read fails
// and returns zero or empty, so a decoder only has to test done() at the end.
class Reader {
public:
    Reader(const uint8_t* data, size_t len) : p_(data), left_(len) {}
    explicit Reader(const std::vector<uint8_t>& v) : Reader(v.data(), v.size()) {}
    bool ok() const { return ok_; }
    // True if everything was read and nothing failed.
    bool done() const { return ok_ && left_ == 0; }
    void fail() {
        ok_ = false;
        left_ = 0;
    }
    uint8_t u8() {
        const uint8_t* p = take(1);
        return p ? p[0] : 0;
    }
    bool boolean() {
        const uint8_t v = u8();
        if (v > 1) fail();
        return v == 1;
    }
    uint16_t u16() {
        const uint8_t* p = take(2);
        return p ? uint16_t(p[0] | p[1] << 8) : 0;
    }
    uint32_t u32() {
        const uint8_t* p = take(4);
        return p ? load32(p) : 0;
    }
    uint64_t u64() {
        const uint64_t lo = u32();
        return lo | uint64_t(u32()) << 32;
    }
    // A length-prefixed block of at most `max` bytes, borrowed from the payload.
    std::string_view view(size_t max) {
        const uint32_t n = u32();
        if (n > max) {
            fail();
            return {};
        }
        const uint8_t* p = take(n);
        return p && n ? std::string_view(reinterpret_cast<const char*>(p), n) : std::string_view{};
    }
    std::string str(size_t max) { return std::string(view(max)); }

private:
    const uint8_t* take(size_t n) {
        if (!ok_ || n > left_) {
            fail();
            return nullptr;
        }
        const uint8_t* p = p_;
        p_ += n;
        left_ -= n;
        return p;
    }
    const uint8_t* p_;
    size_t left_;
    bool ok_ = true;
};

// ---------------------------------------------------------------- Validation

inline bool isHttpToken(std::string_view s) {
    if (s.empty()) return false;
    for (const char c : s) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              std::string_view("!#$%&'*+-.^_`|~").find(c) != std::string_view::npos))
            return false;
    }
    return true;
}
// No control characters (a tab is allowed in header values).
inline bool isText(std::string_view s, bool allowTab = false) {
    for (const unsigned char c : s) {
        if (c == 127 || (c < 32 && !(allowTab && c == '\t'))) return false;
    }
    return true;
}
// A numeric address as getnameinfo prints it, with an optional IPv6 zone.
inline bool isAddressText(std::string_view s) {
    if (s.empty() || s.size() > 128) return false;
    for (const char c : s) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' ||
              c == ':' || c == '%' || c == '-' || c == '_'))
            return false;
    }
    return true;
}
// Printable ASCII plus CR, LF and tab: what an SDP or a diagnostic string holds.
inline bool isPrintable(std::string_view s, bool allowLines) {
    for (const unsigned char c : s) {
        if (c >= 32 && c < 127) continue;
        if (allowLines && (c == '\r' || c == '\n' || c == '\t')) continue;
        return false;
    }
    return true;
}

// ------------------------------------------------------------------ Messages

using Pairs = std::vector<std::pair<std::string, std::string>>;

template <class Map>
inline void writePairs(Writer& w, const Map& map) {
    w.u32(uint32_t(map.size()));
    for (const auto& [k, v] : map) {
        w.str(k);
        w.str(v);
    }
}

struct RequestHead {
    std::string method, path, remoteAddr;
    Pairs headers, params;
    uint64_t contentLength = 0;
    uint16_t remotePort = 0;
};

// What the network process parsed out of one HTTP request. Refused unless it
// could have come from a correct parser.
inline bool decodeRequestHead(const uint8_t* data, size_t len, RequestHead& out) {
    Reader r(data, len);
    out.method = r.str(32);
    out.path = r.str(kMaxFieldBytes);
    out.remoteAddr = r.str(128);
    out.remotePort = r.u16();
    out.contentLength = r.u64();
    size_t total = out.path.size();
    auto pairs = [&](Pairs& into, bool headers) {
        const uint32_t count = r.u32();
        if (count > kMaxFields) return false;
        into.clear();
        into.reserve(count);
        for (uint32_t i = 0; i < count && r.ok(); ++i) {
            std::string k = r.str(kMaxFieldBytes), v = r.str(kMaxFieldBytes);
            total += k.size() + v.size();
            if (total > kMaxFieldBytes) return false;
            if (headers) {
                // Header names arrive lower-cased.
                if (!isHttpToken(k) || !isText(v, true)) return false;
                for (const char c : k)
                    if (c >= 'A' && c <= 'Z') return false;
            } else if (!isText(k) || !isText(v)) {
                return false;
            }
            into.emplace_back(std::move(k), std::move(v));
        }
        return r.ok();
    };
    if (!pairs(out.headers, true) || !pairs(out.params, false) || !r.done()) return false;
    return isHttpToken(out.method) && !out.path.empty() && out.path.front() == '/' && isText(out.path) &&
           isAddressText(out.remoteAddr);
}

struct RtcStats {
    bool connected = false, iceConnected = false, dtlsConnected = false;
    bool audioEnabled = false, sctpConnected = false, datachannelOpen = false;
    uint64_t packetsSent = 0, bytesSent = 0, framesSent = 0, pliCount = 0, firCount = 0, nackCount = 0,
             rtcpRrReceived = 0, slabDrops = 0;
    uint32_t targetBitrate = 0;
    uint8_t codec = 0;  // 0: H.264, 1: H.265.
    int32_t h265ProfileId = 0;
    std::string profileLevelId;  // At most 15 characters.
    std::string fmtp;            // At most 127 characters.
};

inline void writeStats(Writer& w, const RtcStats& s) {
    for (const bool b : {s.connected, s.iceConnected, s.dtlsConnected, s.audioEnabled, s.sctpConnected,
                         s.datachannelOpen})
        w.boolean(b);
    for (const uint64_t v : {s.packetsSent, s.bytesSent, s.framesSent, s.pliCount, s.firCount, s.nackCount,
                             s.rtcpRrReceived, s.slabDrops})
        w.u64(v);
    w.u32(s.targetBitrate);
    w.u8(s.codec);
    w.u32(uint32_t(s.h265ProfileId));
    w.str(s.profileLevelId);
    w.str(s.fmtp);
}

inline bool readStats(Reader& r, RtcStats& s) {
    for (bool* b : {&s.connected, &s.iceConnected, &s.dtlsConnected, &s.audioEnabled, &s.sctpConnected,
                    &s.datachannelOpen})
        *b = r.boolean();
    for (uint64_t* v : {&s.packetsSent, &s.bytesSent, &s.framesSent, &s.pliCount, &s.firCount, &s.nackCount,
                        &s.rtcpRrReceived, &s.slabDrops})
        *v = r.u64();
    s.targetBitrate = r.u32();
    s.codec = r.u8();
    s.h265ProfileId = int32_t(r.u32());
    s.profileLevelId = r.str(15);
    s.fmtp = r.str(127);
    return r.ok() && s.codec <= 1 && s.h265ProfileId >= 0 && s.h265ProfileId <= 255 &&
           isPrintable(s.profileLevelId, false) && isPrintable(s.fmtp, false);
}

// The reply to RtcOffer.
struct Offered {
    int32_t result = -1;
    std::string answer;
    RtcStats stats;
};

inline bool decodeOffered(const uint8_t* data, size_t len, Offered& out) {
    Reader r(data, len);
    out.result = int32_t(r.u32());
    out.answer = r.str(kMaxAnswer);
    return readStats(r, out.stats) && r.done() && isPrintable(out.answer, true);
}

// Facts the network process reports about itself at startup. Diagnostics only:
// the host checks the token itself before letting the process run.
struct Hello {
    uint32_t pid = 0, integrity = 0;
    bool systemSid = false, parentOpened = false, win32kLocked = false;
    std::string account;  // A SID string.
    std::string problem;  // Why the process refused to run; empty when ready.
};

inline bool decodeHello(const uint8_t* data, size_t len, Hello& out) {
    Reader r(data, len);
    out.pid = r.u32();
    out.integrity = r.u32();
    out.systemSid = r.boolean();
    out.parentOpened = r.boolean();
    out.win32kLocked = r.boolean();
    out.account = r.str(200);
    out.problem = r.str(400);
    return r.done() && isPrintable(out.account, false) && isPrintable(out.problem, false);
}

// ------------------------------------------------------------------ Limits

// A token bucket, to bound how fast a hostile peer can make the host act.
class RateLimit {
public:
    RateLimit(double perSecond, double burst) : rate_(perSecond), burst_(burst), tokens_(burst) {}
    bool allow(uint64_t nowMs, double cost = 1.0) {
        if (nowMs > last_) {
            tokens_ += double(nowMs - last_) * rate_ / 1000.0;
            if (tokens_ > burst_) tokens_ = burst_;
            last_ = nowMs;
        }
        if (tokens_ < cost) return false;
        tokens_ -= cost;
        return true;
    }

private:
    double rate_, burst_, tokens_;
    uint64_t last_ = 0;
};

// An input message of the viewer's binary protocol (web/input-sender.js), checked
// for shape before the host's input code sees it. Text messages pass.
inline bool isPlausibleDataChannelMessage(const uint8_t* d, size_t len) {
    if (!d || !len || len > kMaxDataChannel) return false;
    switch (d[0]) {
    case 0x01: return len == 10;
    case 0x02:
    case 0x03: return len == 11;
    case 0x04: return len == 15;
    case 0x05:
    case 0x06: return len >= 4 && d[3] != 0 && len == size_t(4) + d[3];
    case 0x07: return len >= 3 && (d[1] | d[2] << 8) != 0 && len >= size_t(3) + (d[1] | d[2] << 8);
    case 0x08: return len == 11;
    default:
        // Commands such as "request-keyframe" and "sas".
        return d[0] >= 32 && len <= 4096;
    }
}

}  // namespace tv::net

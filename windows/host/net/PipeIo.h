#pragma once
// Frames over the anonymous pipes between the host and its network process.
// Synchronous handles: a write returns once everything is in the pipe.
#include "Wire.h"
#include <windows.h>
#include <algorithm>

namespace tv::net {

// The network process's ends of the pipes. It cannot inherit them: the service
// host is in the user's session and the child in session 0, and Windows does not
// pass inherited handles across sessions. The host duplicates them into the
// suspended child and leaves their values in a named, read-only section.
inline constexpr uint32_t kPipeTableMagic = 0x31545046;  // "FPT1"
inline constexpr size_t kChildPipes = 3 + 2 * kMaxChannels;
struct PipeTable {
    uint32_t magic;
    uint32_t count;
    uint64_t handle[kChildPipes];  // control, media, events, then (request, response) per channel.
};

inline bool writeBytes(HANDLE pipe, const void* data, size_t len) {
    const auto* p = static_cast<const uint8_t*>(data);
    while (len) {
        DWORD wrote = 0;
        if (!WriteFile(pipe, p, DWORD(std::min<size_t>(len, 1u << 20)), &wrote, nullptr) || !wrote) return false;
        p += wrote;
        len -= wrote;
    }
    return true;
}

inline bool readBytes(HANDLE pipe, void* data, size_t len) {
    auto* p = static_cast<uint8_t*>(data);
    while (len) {
        DWORD got = 0;
        if (!ReadFile(pipe, p, DWORD(std::min<size_t>(len, 1u << 20)), &got, nullptr) || !got) return false;
        p += got;
        len -= got;
    }
    return true;
}

// One frame as a single buffer: header followed by payload.
inline std::vector<uint8_t> makeFrame(Msg type, uint32_t id, const void* payload, size_t len) {
    uint8_t header[kFrameHeader];
    encodeHeader(header, {uint32_t(len), type, id});
    std::vector<uint8_t> out;
    out.reserve(kFrameHeader + len);
    out.insert(out.end(), header, header + kFrameHeader);
    const auto* bytes = static_cast<const uint8_t*>(payload);
    if (len) out.insert(out.end(), bytes, bytes + len);
    return out;
}

// The caller serialises writers of the same pipe.
inline bool writeFrame(HANDLE pipe, Msg type, uint32_t id, const void* payload = nullptr, size_t len = 0) {
    const auto frame = makeFrame(type, id, payload, len);
    return writeBytes(pipe, frame.data(), frame.size());
}
inline bool writeFrame(HANDLE pipe, Msg type, uint32_t id, const std::vector<uint8_t>& payload) {
    return writeFrame(pipe, type, id, payload.data(), payload.size());
}

// False on a broken pipe or a frame beyond `limit`. Takes no byte beyond the
// frame; a pipe that is read for longer is better served by a FrameReader.
inline bool readFrame(HANDLE pipe, size_t limit, FrameHeader& header, std::vector<uint8_t>& payload) {
    uint8_t raw[kFrameHeader];
    if (!readBytes(pipe, raw, sizeof(raw)) || !decodeHeader(raw, limit, header)) return false;
    payload.resize(header.length);
    return !header.length || readBytes(pipe, payload.data(), header.length);
}

// Reads a pipe's frames through a buffer, so that a small frame costs one
// ReadFile rather than two, and several that are waiting cost one between them.
// A pipe's ReadFile returns what is there without waiting to fill the buffer.
// One reader per pipe, for as long as the pipe is read.
class FrameReader {
public:
    FrameReader(HANDLE pipe, size_t capacity) : pipe_(pipe), buffer_((std::max)(capacity, kFrameHeader)) {}
    bool read(size_t limit, FrameHeader& header, std::vector<uint8_t>& payload) {
        if (!fill(kFrameHeader)) return false;
        uint8_t raw[kFrameHeader];
        std::memcpy(raw, buffer_.data() + begin_, kFrameHeader);
        if (!decodeHeader(raw, limit, header)) return false;
        begin_ += kFrameHeader;
        payload.resize(header.length);
        const size_t held = (std::min<size_t>)(header.length, end_ - begin_);
        if (held) std::memcpy(payload.data(), buffer_.data() + begin_, held);
        begin_ += held;
        // The rest of a large frame goes straight to where it is wanted.
        return held == header.length || readBytes(pipe_, payload.data() + held, header.length - held);
    }

private:
    bool fill(size_t wanted) {
        if (begin_ == end_) begin_ = end_ = 0;
        else if (buffer_.size() - begin_ < wanted) {
            std::memmove(buffer_.data(), buffer_.data() + begin_, end_ - begin_);
            end_ -= begin_;
            begin_ = 0;
        }
        while (end_ - begin_ < wanted) {
            DWORD got = 0;
            if (!ReadFile(pipe_, buffer_.data() + end_, DWORD(buffer_.size() - end_), &got, nullptr) || !got)
                return false;
            end_ += got;
        }
        return true;
    }
    const HANDLE pipe_;
    std::vector<uint8_t> buffer_;
    size_t begin_ = 0, end_ = 0;
};

}  // namespace tv::net

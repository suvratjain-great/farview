#pragma once
// Run-time switches for three encoder settings, so that they can be compared on
// real hardware (diag/Compare-Farview.ps1). Without them the encoder is
// configured exactly as TailRemote 2.5.0 configures it. No Windows headers: the
// ranges and arithmetic are unit-tested on any platform
// (windows/tests/test_encoder_tuning.cpp). Reading them is in TuningStore.h.
#include <algorithm>
#include <cstdint>

namespace tv {

// Zero, or -1 for the quality setting, leaves the default.
struct EncoderTuning {
    // Size of the decoder buffer the rate control assumes, in milliseconds of
    // the bitrate the encoder starts with. Unset: bitrate/2 given as a number of
    // bytes, where Microsoft documents bytes for H.264, so four seconds.
    uint32_t vbvMs = 0;
    // Seconds between H.264 key frames that nobody asked for. Unset: 4. A long
    // interval relies on the viewer's PLI and request-keyframe messages, as
    // HEVC already does with 240 s.
    uint32_t h264KeyframeSeconds = 0;
    // CODECAPI_AVEncCommonQualityVsSpeed: 0 is fastest, 100 best. Unset: 50.
    int qualityVsSpeed = -1;

    bool operator==(const EncoderTuning&) const = default;
    bool any() const { return *this != EncoderTuning{}; }
};

inline constexpr uint32_t kMinVbvMs = 50, kMaxVbvMs = 4000;
inline constexpr uint32_t kMinKeyframeSeconds = 1, kMaxKeyframeSeconds = 240;
inline constexpr uint32_t kMaxQualityVsSpeed = 100;
// The longest key frame interval, in frames, that the encoder is ever given.
inline constexpr int kMaxGopFrames = 7200;

// A value outside its range is ignored, not clamped.
inline void setVbvMs(EncoderTuning& t, uint32_t value) {
    if (value >= kMinVbvMs && value <= kMaxVbvMs) t.vbvMs = value;
}
inline void setH264KeyframeSeconds(EncoderTuning& t, uint32_t value) {
    if (value >= kMinKeyframeSeconds && value <= kMaxKeyframeSeconds) t.h264KeyframeSeconds = value;
}
inline void setQualityVsSpeed(EncoderTuning& t, uint32_t value) {
    if (value <= kMaxQualityVsSpeed) t.qualityVsSpeed = int(value);
}

// CODECAPI_AVEncCommonBufferSize for a bitrate in bits per second.
inline uint32_t vbvBytes(const EncoderTuning& t, int bitrate) {
    const uint64_t rate = uint64_t(std::max(1, bitrate));
    if (!t.vbvMs) return uint32_t(std::max<uint64_t>(1, rate / 2));
    return uint32_t(std::max<uint64_t>(1, rate * t.vbvMs / 8000));
}

// CODECAPI_AVEncMPVGOPSize.
inline uint32_t gopFrames(const EncoderTuning& t, bool hevc, int fps) {
    if (hevc) return uint32_t(std::min(kMaxGopFrames, fps * 240));
    if (!t.h264KeyframeSeconds) return uint32_t(fps * 4);
    return uint32_t(std::min<int64_t>(kMaxGopFrames, int64_t(fps) * t.h264KeyframeSeconds));
}

inline uint32_t qualityVsSpeed(const EncoderTuning& t) {
    return t.qualityVsSpeed < 0 ? 50u : uint32_t(t.qualityVsSpeed);
}

}  // namespace tv

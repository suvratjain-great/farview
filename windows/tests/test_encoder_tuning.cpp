// The encoder switches: what is accepted, and that nothing set means exactly the
// values TailRemote 2.5.0 gives the encoder. Runs on any platform:
//   g++ -std=c++20 -fsanitize=address,undefined -I windows/host
//       windows/tests/test_encoder_tuning.cpp
#include "media/EncoderTuning.h"
#include <cstdio>
#include <cstdlib>
#include <initializer_list>

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

using namespace tv;

int main() {
    const EncoderTuning none;
    CHECK(!none.any());
    for (const int fps : {1, 24, 30, 60, 120, 144, 240}) {
        CHECK(gopFrames(none, false, fps) == uint32_t(fps * 4));
        CHECK(gopFrames(none, true, fps) == uint32_t(std::min(7200, fps * 240)));
    }
    for (const int rate : {-5, 0, 1, 2, 3, 300000, 8000000, 50000000, 100000000, 2147483647}) {
        CHECK(vbvBytes(none, rate) == uint32_t(std::max(1, rate / 2)));
    }
    CHECK(qualityVsSpeed(none) == 50);

    EncoderTuning t;
    for (const uint32_t bad : {0u, 49u, 4001u, 0x80000000u, 0xffffffffu}) setVbvMs(t, bad);
    for (const uint32_t bad : {0u, 241u, 0xffffffffu}) setH264KeyframeSeconds(t, bad);
    for (const uint32_t bad : {101u, 0x80000000u, 0xffffffffu}) setQualityVsSpeed(t, bad);
    CHECK(!t.any());

    setVbvMs(t, 500);
    CHECK(t.any() && t.vbvMs == 500);
    CHECK(vbvBytes(t, 8000000) == 500000);  // Half a second of 1 000 000 bytes a second.
    CHECK(vbvBytes(t, 1) == 1 && vbvBytes(t, 0) == 1);
    setVbvMs(t, 4000);
    CHECK(vbvBytes(t, 2147483647) == 1073741823u);  // No overflow at the largest.
    setVbvMs(t, 9999);
    CHECK(t.vbvMs == 4000);  // Ignored, the earlier value stays.

    setH264KeyframeSeconds(t, 240);
    CHECK(gopFrames(t, false, 60) == 7200 && gopFrames(t, false, 24) == 5760);
    CHECK(gopFrames(t, false, 1000000) == 7200);
    CHECK(gopFrames(t, true, 60) == 7200);  // HEVC is not switched.
    setH264KeyframeSeconds(t, 1);
    CHECK(gopFrames(t, false, 60) == 60);

    setQualityVsSpeed(t, 0);
    CHECK(t.qualityVsSpeed == 0 && qualityVsSpeed(t) == 0);
    setQualityVsSpeed(t, 100);
    CHECK(qualityVsSpeed(t) == 100);
    CHECK(t != none && t == EncoderTuning(t));

    std::puts("encoder tuning tests passed");
}

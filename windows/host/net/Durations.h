#pragma once
// How long something took, many times over, for one line in the log: median,
// 95th percentile and worst. Fixed size; no Windows headers.
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>

namespace tv::net {

// add() may run on one thread while summary() runs on another.
class Durations {
public:
    void add(uint64_t us) {
        buckets_[bucket(us)].fetch_add(1, std::memory_order_relaxed);
        count_.fetch_add(1, std::memory_order_relaxed);
        uint64_t worst = worst_.load(std::memory_order_relaxed);
        while (us > worst && !worst_.compare_exchange_weak(worst, us, std::memory_order_relaxed)) {}
    }
    uint64_t count() const { return count_.load(std::memory_order_relaxed); }
    // The upper bound of the bucket holding that percentile, in microseconds.
    uint64_t percentile(unsigned percent) const {
        const uint64_t total = count();
        if (!total) return 0;
        const uint64_t rank = (total * percent + 99) / 100;
        uint64_t seen = 0;
        for (unsigned i = 0; i < kBuckets; ++i) {
            seen += buckets_[i].load(std::memory_order_relaxed);
            if (seen >= rank) return i + 1 == kBuckets ? worst() : upper(i);
        }
        return worst();
    }
    uint64_t worst() const { return worst_.load(std::memory_order_relaxed); }
    std::string summary() const {
        char text[96];
        std::snprintf(text, sizeof(text), "median %.1f ms, 95%% %.1f ms, worst %.1f ms", double(percentile(50)) / 1000.0,
                      double(percentile(95)) / 1000.0, double(worst()) / 1000.0);
        return text;
    }

private:
    // Tenths of a millisecond up to 10 ms, then whole ones up to 250 ms, then the rest.
    static constexpr unsigned kFine = 100, kCoarse = 240, kBuckets = kFine + kCoarse + 1;
    static unsigned bucket(uint64_t us) {
        if (us < 10000) return unsigned(us / 100);
        if (us < 250000) return kFine + unsigned((us - 10000) / 1000);
        return kBuckets - 1;
    }
    static uint64_t upper(unsigned i) {
        return i < kFine ? (uint64_t(i) + 1) * 100 : 10000 + (uint64_t(i - kFine) + 1) * 1000;
    }
    std::atomic<uint32_t> buckets_[kBuckets]{};
    std::atomic<uint64_t> count_{0}, worst_{0};
};

}  // namespace tv::net

#pragma once
// Failed-authentication limiter for the Direct Network listener.
// No Windows headers: unit-tested on any platform. Not thread safe.
#include <algorithm>
#include <chrono>
#include <string>
#include <string_view>
#include <vector>

namespace tv {

// Two limits over a sliding window:
//  - per peer address, and
//  - across all addresses, so rotating source addresses gains nothing.
// Peers that have presented the right token are exempt from the global limit
// only, so a noisy stranger cannot lock the owner's devices out. Entries are
// never evicted to make room: rejected attempts are not recorded, which bounds
// the table by the limits themselves.
class AuthRateLimiter {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr size_t kPeerLimit = 5;
    static constexpr size_t kGlobalLimit = 30;
    static constexpr size_t kMaxTrustedPeers = 16;
    static constexpr size_t kMaxRecorded = kGlobalLimit + kMaxTrustedPeers * kPeerLimit;
    static constexpr std::chrono::seconds kWindow{60};

    // Seconds `peer` must wait before it may try again; 0 if it may try now.
    int retryAfter(std::string_view peer, Clock::time_point now) {
        expire(now);
        size_t mine = 0;
        Clock::time_point mineOldest{};
        for (const auto& f : failures_) {
            if (f.peer != peer) continue;
            if (!mine++) mineOldest = f.at;
        }
        int wait = 0;
        if (mine >= kPeerLimit) wait = secondsLeft(mineOldest, now);
        if (failures_.size() >= kGlobalLimit && !isTrusted(peer))
            wait = std::max(wait, secondsLeft(failures_[failures_.size() - kGlobalLimit].at, now));
        return wait;
    }

    // Call only after retryAfter() returned 0 for this peer.
    void recordFailure(std::string_view peer, Clock::time_point now) {
        expire(now);
        if (failures_.size() < kMaxRecorded) failures_.push_back({std::string(peer), now});
    }

    // A correct token was presented.
    void recordSuccess(std::string_view peer) {
        std::erase_if(failures_, [&](const Failure& f) { return f.peer == peer; });
        trust(peer);
    }

    // A valid session cookie was presented.
    void trust(std::string_view peer) {
        std::erase(trusted_, peer);
        trusted_.emplace_back(peer);
        if (trusted_.size() > kMaxTrustedPeers) trusted_.erase(trusted_.begin());
    }

    bool isTrusted(std::string_view peer) const {
        return std::find(trusted_.begin(), trusted_.end(), peer) != trusted_.end();
    }

    void expire(Clock::time_point now) {
        std::erase_if(failures_, [&](const Failure& f) { return now - f.at >= kWindow; });
    }

    void clear() {
        failures_.clear();
        trusted_.clear();
    }

    size_t recorded() const { return failures_.size(); }

private:
    struct Failure {
        std::string peer;
        Clock::time_point at;
    };
    static int secondsLeft(Clock::time_point since, Clock::time_point now) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - since).count();
        const long long total = std::chrono::duration_cast<std::chrono::milliseconds>(kWindow).count();
        const long long left = (total - elapsed + 999) / 1000;
        return static_cast<int>(std::clamp<long long>(left, 1, kWindow.count()));
    }
    std::vector<Failure> failures_;  // Oldest first.
    std::vector<std::string> trusted_;  // Least recently seen first.
};

}  // namespace tv

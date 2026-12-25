#pragma once
// The host's queue in front of one pipe to the network process. Also built by
// tests/ipc_bench on Linux, with its own <windows.h> over POSIX pipes.
#include "PipeIo.h"
#include <condition_variable>
#include <deque>
#include <mutex>

namespace tv::net {

inline constexpr size_t kMaxQueuedControl = 32 * 1024 * 1024;
inline constexpr size_t kMaxQueuedVideo = 8 * 1024 * 1024;
inline constexpr size_t kMaxQueuedAudio = 256 * 1024;

// Writes frames to one pipe from its own thread, so no caller ever waits on the
// network process.
class PipeWriter {
public:
    void run(HANDLE pipe) {
        for (;;) {
            std::vector<uint8_t> frame;
            {
                std::unique_lock lock(mutex_);
                ready_.wait(lock, [&] { return closed_ || !urgent_.empty() || !bulk_.empty(); });
                if (closed_) return;
                auto& queue = urgent_.empty() ? bulk_ : urgent_;
                (urgent_.empty() ? bulkBytes_ : urgentBytes_) -= queue.front().size();
                frame = std::move(queue.front());
                queue.pop_front();
            }
            if (!writeBytes(pipe, frame.data(), frame.size())) return close();
        }
    }
    void close() {
        {
            std::lock_guard lock(mutex_);
            closed_ = true;
            urgent_.clear();
            bulk_.clear();
        }
        ready_.notify_all();
    }
    // False if closed or if `limit` bytes of this class are already waiting.
    bool push(std::vector<uint8_t> frame, bool urgent, size_t limit) {
        {
            std::lock_guard lock(mutex_);
            size_t& waiting = urgent ? urgentBytes_ : bulkBytes_;
            if (closed_ || waiting + frame.size() > limit) return false;
            waiting += frame.size();
            (urgent ? urgent_ : bulk_).push_back(std::move(frame));
        }
        ready_.notify_one();
        return true;
    }
    // For video: as push(), but a frame larger than the limit is accepted when
    // nothing is waiting.
    bool pushVideo(std::vector<uint8_t> frame) {
        {
            std::lock_guard lock(mutex_);
            if (closed_ || (bulkBytes_ && bulkBytes_ + frame.size() > kMaxQueuedVideo)) return false;
            bulkBytes_ += frame.size();
            bulk_.push_back(std::move(frame));
        }
        ready_.notify_one();
        return true;
    }

private:
    std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<std::vector<uint8_t>> urgent_, bulk_;
    size_t urgentBytes_ = 0, bulkBytes_ = 0;
    bool closed_ = false;
};

}  // namespace tv::net

#pragma once
// Shared by net/NetSandbox.cpp (processes and requests) and net/RtcProxy.cpp
// (the tailrtc API carried over the pipes). Everything that arrives from a
// network process is treated as hostile.
#include "Durations.h"
#include "PipeWriter.h"
#include "SandboxLaunch.h"
#include "tailrtc.h"
#include <atomic>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace tv::net {

inline constexpr size_t kMaxTransports = 64;

struct State;

// One network process, from its launch to its death.
struct Child : std::enable_shared_from_this<Child> {
    std::shared_ptr<State> state;
    SandboxChild process;
    std::atomic<bool> dead{false};
    PipeWriter control, media;
    std::atomic<uint64_t> lastFrameMs{0};
    std::atomic<bool> inCallback{false};

    std::mutex replyMutex;
    std::condition_variable replied;
    std::set<uint64_t> awaited;
    std::map<uint64_t, std::vector<uint8_t>> replies;

    std::mutex rtcMutex;
    std::map<uint32_t, std::shared_ptr<tailrtc_s>> transports;
    uint32_t nextTransport = 1;

    bool channelStarted[kMaxChannels] = {};  // Event thread only.

    void start();
    // Kills the process. Its event thread then reports every session as gone.
    void die(const std::string& why);
    bool send(Msg type, uint32_t id, const std::vector<uint8_t>& payload = {});
    // Sends and waits for the matching reply. Kills an unresponsive process.
    bool call(Msg type, uint32_t id, const std::vector<uint8_t>& payload, Msg expect, std::vector<uint8_t>& reply);
    std::shared_ptr<tailrtc_s> transport(uint32_t id);

private:
    void readEvents();
    bool handle(const FrameHeader& header, const std::vector<uint8_t>& payload);
    void serveChannel(size_t index);
};

// The child whose request this thread is handling: where tailrtc_create() puts a
// new transport.
extern thread_local Child* currentChild;

// An event for one transport. False if it breaks the protocol.
bool handleTransportEvent(Child& child, const FrameHeader& header, const std::vector<uint8_t>& payload);
// Reports every transport of a dead child as disconnected.
void disconnectTransports(Child& child);

}  // namespace tv::net

struct tailrtc_s {
    std::shared_ptr<tv::net::Child> child;
    uint32_t id = 0;
    tailrtc_config_t config{};
    // Held while a callback runs, so tailrtc_destroy() can wait it out.
    std::recursive_mutex callbackMutex;
    bool closed = false;
    std::atomic<bool> connected{false}, disconnected{false}, wantH265{false}, needKeyframe{false};
    std::mutex statsMutex;
    tv::net::RtcStats stats;
    // For the line logged when the session ends.
    tv::net::Durations frameAge;
    std::atomic<uint64_t> framesRefused{0};
    // Event thread only.
    int channelOpens = 0;
    tv::net::RateLimit messages{4000, 8000}, bytes{4.0 * 1024 * 1024, 16.0 * 1024 * 1024}, keyframes{20, 40},
        bitrates{50, 100};
};

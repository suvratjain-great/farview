#pragma once
// The network process (TailRemoteNet.exe): it parses every byte that comes from
// the network and nothing else. It holds no settings, keys or tokens and reaches
// the host only over the pipe handles it was started with.
#include "../PipeIo.h"
#include <windows.h>
#include <string>
#include <vector>

namespace tv::netchild {

struct Pipes {
    HANDLE control = nullptr, media = nullptr, events = nullptr;
    HANDLE request[net::kMaxChannels] = {};   // To the host.
    HANDLE response[net::kMaxChannels] = {};  // From the host.
};

// Thread safe. The process exits if the host is gone.
void sendEvent(net::Msg type, uint32_t id, const void* data = nullptr, size_t len = 0);
inline void sendEvent(net::Msg type, uint32_t id, const std::vector<uint8_t>& payload) {
    sendEvent(type, id, payload.data(), payload.size());
}
void logLine(const std::string& text);

// Why a media transport cannot be made here; empty when it can.
std::string rtcSelfTest();

void httpInit(const Pipes& pipes);
void httpListen(uint32_t listener, net::Reader& r);
void httpUnlisten(uint32_t listener);

// From the control pipe.
void rtcControl(net::Msg type, uint32_t id, net::Reader& r);
// From the media pipe.
void rtcMedia(net::Msg type, uint32_t id, const std::vector<uint8_t>& payload);
// Sends statistics and keeps the timer fine while there are sessions.
void rtcTick();

}  // namespace tv::netchild

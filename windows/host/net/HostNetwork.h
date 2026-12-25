#pragma once
// Where the host's network-facing work happens. The product and the HTTP test
// fixture use sandboxNetwork() (net/NetSandbox.cpp): separate, unprivileged
// processes. There is no in-process implementation in the product.
#include "../TailHTTP.h"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace tv {

struct NetProcessInfo {
    std::string name;  // "tailnet" or "lan".
    bool running = false;
    uint32_t pid = 0;
    std::string account;  // A SID string.
    uint32_t integrity = 0;
    int tier = 0;  // 1 is the full sandbox; see net/SandboxLaunch.h.
    bool enforced = true;  // False only in the Wine test fixture.
    uint32_t restarts = 0;
    std::string error;
};

class HostNetwork {
public:
    virtual ~HostNetwork() = default;
    // A listener in the process that serves the tailnet, or the LAN.
    virtual std::shared_ptr<http::Transport> transport(bool lan) = 0;
    virtual std::vector<NetProcessInfo> processes() = 0;
};

std::shared_ptr<HostNetwork> sandboxNetwork();

}  // namespace tv

#pragma once
// Starts TailRemoteNet.exe with a token that can do as little as possible.
#include "Wire.h"
#include <windows.h>
#include <string>

namespace tv::net {

// What every tier keeps: never SYSTEM (LocalService under the service, the
// user's own token otherwise), no privileges but traverse, Administrators
// disabled, low integrity, a job that kills it with the host, and only its pipe
// handles. Later tiers give up hardening that some Windows setups may refuse:
//   1  all of the above, a write-restricted token, no win32k calls, no dynamic code
//   2  without the win32k and dynamic code mitigations
//   3  without the write restriction, in the host's own session
inline constexpr int kSandboxTiers = 3;

// The host's ends. Closed by the destructor, which also kills the process.
struct SandboxChild {
    SandboxChild() = default;
    SandboxChild(const SandboxChild&) = delete;
    SandboxChild& operator=(const SandboxChild&) = delete;
    ~SandboxChild();
    void terminate();
    HANDLE process = nullptr, job = nullptr;
    HANDLE control = nullptr, media = nullptr, events = nullptr;
    HANDLE request[kMaxChannels] = {};   // Read.
    HANDLE response[kMaxChannels] = {};  // Written.
    int tier = 0;
    bool enforced = true;
    // As seen by the host in the child's token.
    std::string account;
    uint32_t integrity = 0;
    Hello hello;
};

// False, with `error`, if no confined process could be started at this tier.
// There is no unconfined fallback.
bool launchSandbox(const std::wstring& exe, int tier, SandboxChild& out, std::string& error);

}  // namespace tv::net

namespace tv {
// True only in the HTTP test fixture running under Wine, which cannot enforce
// tokens. The product links net/SandboxStrict.cpp, where this is constant false.
bool sandboxPolicyIsAdvisory();
}

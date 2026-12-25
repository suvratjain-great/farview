#pragma once
#include <windows.h>

namespace tv {

// Whether this process runs as SYSTEM, as the Remote Unlock service's host does.
inline bool runningAsSystem() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    alignas(TOKEN_USER) BYTE buffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD size = 0;
    const bool system = GetTokenInformation(token, TokenUser, buffer, sizeof(buffer), &size) &&
                        IsWellKnownSid(reinterpret_cast<TOKEN_USER*>(buffer)->User.Sid, WinLocalSystemSid);
    CloseHandle(token);
    return system;
}

}  // namespace tv

// The HTTP test fixture's replacement for windows/host/net/SandboxStrict.cpp.
// Wine accepts the sandbox calls but cannot enforce them, so there, and only
// there, the token checks are logged instead of refused. On real Windows the
// fixture enforces them like the product.
#include <windows.h>

namespace tv {
bool sandboxPolicyIsAdvisory() {
    return GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != nullptr;
}
}  // namespace tv

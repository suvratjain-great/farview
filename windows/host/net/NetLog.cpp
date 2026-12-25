#include "NetLog.h"
#include "../ServiceIdentity.h"
#include "../WinFs.h"
#include <windows.h>
#include <shlobj.h>
#include <cstdio>
#include <mutex>

namespace tv {
namespace {
constexpr uint64_t kMaxLog = 512 * 1024;
}  // namespace

std::wstring netLogPath() {
    static const std::wstring path = [] {
        std::wstring dir;
        if (runningAsSystem()) {
            wchar_t exe[1024];
            const DWORD n = GetModuleFileNameW(nullptr, exe, ARRAYSIZE(exe));
            if (n && n < ARRAYSIZE(exe)) dir = fs::parentPath(exe);
        } else {
            PWSTR local = nullptr;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) {
                dir = fs::join(local, L"TailRemote");
                CreateDirectoryW(dir.c_str(), nullptr);
            }
            CoTaskMemFree(local);
        }
        return dir.empty() ? std::wstring() : fs::join(dir, L"net.log");
    }();
    return path;
}

void netLog(const std::string& line, bool event) {
    static std::mutex mutex;
    SYSTEMTIME t;
    GetSystemTime(&t);
    char stamp[64];
    std::snprintf(stamp, sizeof(stamp), "%04u-%02u-%02uT%02u:%02u:%02uZ [%lu] ", t.wYear, t.wMonth, t.wDay, t.wHour,
                  t.wMinute, t.wSecond, GetCurrentProcessId());
    const std::string out = stamp + line + "\r\n";
    OutputDebugStringA(("TailRemote net: " + out).c_str());
    std::lock_guard lock(mutex);
    const std::wstring path = netLogPath();
    if (!path.empty()) {
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data) &&
            (uint64_t(data.nFileSizeHigh) << 32 | data.nFileSizeLow) > kMaxLog)
            MoveFileExW(path.c_str(), (path + L".1").c_str(), MOVEFILE_REPLACE_EXISTING);
        HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                  OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            DWORD wrote = 0;
            WriteFile(file, out.data(), DWORD(out.size()), &wrote, nullptr);
            CloseHandle(file);
        }
    }
    if (event) {
        if (HANDLE source = RegisterEventSourceW(nullptr, L"TailRemote")) {
            const char* text = line.c_str();
            ReportEventA(source, EVENTLOG_WARNING_TYPE, 0, 1, nullptr, 1, 0, &text, nullptr);
            DeregisterEventSource(source);
        }
    }
}

}  // namespace tv

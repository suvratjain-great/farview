#include "LanApproval.h"
#include "WinFs.h"
#include <windows.h>
#include <shellapi.h>
#include <objbase.h>

namespace tv::lan {
namespace {
constexpr const wchar_t* kKey = L"SOFTWARE\\TailRemote\\Direct";
constexpr const wchar_t* kValue = L"Allowed";
}  // namespace

bool approved() {
    DWORD value = 0, size = sizeof(value);
    return RegGetValueW(HKEY_LOCAL_MACHINE, kKey, kValue, RRF_RT_REG_DWORD | 0x00010000 /* 64-bit view */, nullptr,
                        &value, &size) == ERROR_SUCCESS &&
           value == 1;
}

bool recorded() {
    DWORD value = 0, size = sizeof(value);
    return RegGetValueW(HKEY_LOCAL_MACHINE, kKey, kValue, RRF_RT_REG_DWORD | 0x00010000, nullptr, &value, &size) ==
           ERROR_SUCCESS;
}

void forget() { RegDeleteKeyExW(HKEY_LOCAL_MACHINE, kKey, KEY_WOW64_64KEY, 0); }

bool setApproved(bool allowed) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, kKey, 0, nullptr, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &key,
                        nullptr) != ERROR_SUCCESS)
        return false;
    const DWORD value = allowed ? 1 : 0;
    const bool ok = RegSetValueExW(key, kValue, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value)) ==
                    ERROR_SUCCESS;
    RegCloseKey(key);
    return ok;
}

bool requestApproval() {
    wchar_t self[1024];
    const DWORD n = GetModuleFileNameW(nullptr, self, ARRAYSIZE(self));
    if (!n || n >= ARRAYSIZE(self)) return false;
    // The CLI and the panel both live next to TailRemote.exe.
    const std::wstring exe = fs::join(fs::parentPath(self), L"TailRemote.exe");
    if (!fs::exists(exe)) return false;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    SHELLEXECUTEINFOW info{sizeof(info)};
    info.fMask = SEE_MASK_NOCLOSEPROCESS;
    info.lpVerb = L"runas";
    info.lpFile = exe.c_str();
    info.lpParameters = L"--allow-direct";
    info.nShow = SW_HIDE;
    bool ok = ShellExecuteExW(&info) != FALSE;
    if (ok && info.hProcess) {
        DWORD code = 1;
        ok = WaitForSingleObject(info.hProcess, 60000) == WAIT_OBJECT_0 && GetExitCodeProcess(info.hProcess, &code) &&
             code == 0;
        CloseHandle(info.hProcess);
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return ok;
}

}  // namespace tv::lan

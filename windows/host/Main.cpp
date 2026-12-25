#include "media/TimerResolution.h"
#include "media/WgcTrayBridge.h"
#include "cli/Cli.h"
#include "Firewall.h"
#include "HostArgs.h"
#include "Host.h"
#include "LanApproval.h"
#include "net/HostNetwork.h"
#include "I18n.h"
#include "Json.h"
#include "Service.h"
#include "SettingsStore.h"
#include "Tailnet.h"
#include "transfer/Transfer.h"
#include "VirtualDisplay.h"
#include "WinFs.h"
#include <windows.h>
#include <aclapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <roapi.h>
#include <algorithm>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace tv {
int runPanel(HINSTANCE instance, std::wstring_view cmdLine, int show);
}
namespace installer {
int runInstaller(HINSTANCE instance, int show);
}

namespace {
std::atomic_bool quitting = false;
std::atomic_bool quitRequested = false;
HANDLE stopEvent = nullptr;
NOTIFYICONDATAW icon{sizeof(icon)};
constexpr UINT tray = WM_APP + 1;
constexpr UINT msgStartupWarning = WM_APP + 2;
constexpr UINT msgOpenPanel = WM_APP + 3;
constexpr wchar_t kPanelWindowClass[] = L"Farview.NativePanel";
constexpr wchar_t kPanelPortProp[] = L"Farview.ApiPort";
UINT taskbarCreatedMsg = 0;

struct LaunchedPanel {
    HANDLE process = nullptr;
    DWORD pid = 0;
};

std::mutex panelLaunchMutex;
std::vector<LaunchedPanel> launchedPanels;
std::vector<DWORD> quitClosedPanelPids;

std::mutex startupWarningMutex;
std::wstring startupWarningText;

uint16_t trayApiPort() {
    static const uint16_t cached = []() -> uint16_t {
        wchar_t buf[16]{};
        DWORD n = GetEnvironmentVariableW(L"FARVIEW_PANEL_PORT", buf, ARRAYSIZE(buf));
        if (n > 0 && n < ARRAYSIZE(buf)) {
            wchar_t* end = nullptr;
            unsigned long v = wcstoul(buf, &end, 10);
            if (end && *end == L'\0' && v >= 1024 && v <= 65535) {
                return static_cast<uint16_t>(v);
            }
        }
        return 17581;
    }();
    return cached;
}

bool isMutexPresent(const wchar_t* name) {
    HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, name);
    if (m) {
        CloseHandle(m);
        return true;
    }
    return GetLastError() == ERROR_ACCESS_DENIED;
}

bool ownedBySystemOrAdministrators(HANDLE object) {
    PSID owner = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (GetSecurityInfo(object, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION,
                        &owner, nullptr, nullptr, nullptr, &sd) != ERROR_SUCCESS) return false;
    const bool trusted = owner && (IsWellKnownSid(owner, WinLocalSystemSid) ||
                                   IsWellKnownSid(owner, WinBuiltinAdministratorsSid));
    LocalFree(sd);
    return trusted;
}

bool isServiceHostRunning() {
    return isMutexPresent(L"Global\\Farview.Host");
}

void waitForServiceHost(DWORD timeoutMs) {
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    while (!quitting && !isServiceHostRunning() && GetTickCount64() < deadline) {
        Sleep(100);
    }
}

bool spawnPanelProcess(const wchar_t* params, PROCESS_INFORMATION& pi) {
    auto dir = tv::executableDirectory();
    auto app = tv::fs::join(dir, L"Farview.exe");
    std::wstring cmdLine = L"\"" + app + L"\" --panel";
    if (params && *params) {
        cmdLine += L" ";
        cmdLine += params;
    }
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWNORMAL;
    if (!CreateProcessW(app.c_str(), cmdLine.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi)) {
        return false;
    }
    AllowSetForegroundWindow(pi.dwProcessId);
    CloseHandle(pi.hThread);
    return true;
}

void requestOpenPanelOnExistingTray() {
    const ULONGLONG deadline = GetTickCount64() + 5000;
    while (true) {
        if (HWND existing = FindWindowW(L"FarviewHost", nullptr)) {
            DWORD pid = 0;
            if (GetWindowThreadProcessId(existing, &pid) && pid) {
                AllowSetForegroundWindow(pid);
            }
            if (PostMessageW(existing, msgOpenPanel, 0, 0)) return;
            if (GetLastError() == ERROR_ACCESS_DENIED) {
                PROCESS_INFORMATION pi{};
                if (spawnPanelProcess(nullptr, pi)) CloseHandle(pi.hProcess);
            }
            return;
        }
        if (!isMutexPresent(L"Local\\Farview.Tray") && !isMutexPresent(L"Local\\Farview.Host")) {
            return;
        }
        if (GetTickCount64() >= deadline) return;
        Sleep(25);
    }
}

void closeExistingTrayAndWait(DWORD timeoutMs) {
    HWND existing = FindWindowW(L"FarviewHost", nullptr);
    if (!existing) return;
    DWORD pid = 0;
    GetWindowThreadProcessId(existing, &pid);
    HANDLE proc = (pid && pid != GetCurrentProcessId()) ? OpenProcess(SYNCHRONIZE, FALSE, pid) : nullptr;
    PostMessageW(existing, WM_CLOSE, 0, 0);
    if (proc) {
        WaitForSingleObject(proc, timeoutMs);
        CloseHandle(proc);
    } else {
        const ULONGLONG deadline = GetTickCount64() + timeoutMs;
        while (IsWindow(existing) && GetTickCount64() < deadline) Sleep(50);
    }
}

HANDLE acquireTrayMutexWithHandoff(bool serviceMode, bool managedService, bool openPanelOnExisting) {
    HANDLE traySingle = CreateMutexW(nullptr, FALSE, L"Local\\Farview.Tray");
    const DWORD err = GetLastError();
    const bool trayExists = (traySingle && err == ERROR_ALREADY_EXISTS) ||
                            (!traySingle && err == ERROR_ACCESS_DENIED);
    if (!traySingle && !trayExists) return nullptr;
    if (!trayExists) return traySingle;

    // Wait for an existing Local\Farview.Tray mutex to clear during mode transitions.
    bool shouldReplace = !serviceMode;
    if (serviceMode && isMutexPresent(L"Local\\Farview.Host")) {
        shouldReplace = true;
    }
    if (!shouldReplace) {
        if (openPanelOnExisting) {
            if (managedService) {
                auto sr = tv::ensureServiceRunning(true);
                if (sr.status == tv::ServiceStartStatus::Failed && !sr.error.empty()) {
                    std::wstring text = tv::i18n::toWide(sr.error);
                    OutputDebugStringW(text.c_str());
                    MessageBoxW(nullptr, text.c_str(), L"Farview", MB_ICONWARNING);
                }
                if (sr.status == tv::ServiceStartStatus::AlreadyRunning ||
                    sr.status == tv::ServiceStartStatus::Started) {
                    waitForServiceHost(5000);
                }
            } else if (serviceMode) {
                waitForServiceHost(2000);
            }
            requestOpenPanelOnExistingTray();
        }
        if (traySingle) CloseHandle(traySingle);
        return nullptr;
    }

    if (traySingle) CloseHandle(traySingle);
    closeExistingTrayAndWait(5000);
    const ULONGLONG deadline = GetTickCount64() + 5000;
    while (GetTickCount64() < deadline) {
        traySingle = CreateMutexW(nullptr, FALSE, L"Local\\Farview.Tray");
        if (!traySingle) return nullptr;
        if (GetLastError() != ERROR_ALREADY_EXISTS) return traySingle;
        CloseHandle(traySingle);
        Sleep(100);
    }
    return nullptr;
}

void pruneExitedPanelsLocked() {
    auto it = launchedPanels.begin();
    while (it != launchedPanels.end()) {
        if (!it->process || WaitForSingleObject(it->process, 0) != WAIT_TIMEOUT) {
            if (it->process) CloseHandle(it->process);
            it = launchedPanels.erase(it);
        } else {
            ++it;
        }
    }
}

void panel(const wchar_t* params = nullptr) {
    std::lock_guard lock(panelLaunchMutex);
    if (quitting.load()) return;
    pruneExitedPanelsLocked();
    PROCESS_INFORMATION pi{};
    if (spawnPanelProcess(params, pi)) {
        launchedPanels.push_back({pi.hProcess, pi.dwProcessId});
    }
}

void closeOpenPanelsForPort(uint16_t targetPort, std::vector<DWORD>& closedPids, bool* accessDeniedOut = nullptr) {
    struct EnumCtx {
        uint16_t targetPort = 17581;
        std::vector<DWORD>* closedPids = nullptr;
        bool accessDenied = false;
    } ctx{targetPort, &closedPids};
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<EnumCtx*>(lp);
        wchar_t cls[64]{};
        if (!GetClassNameW(hwnd, cls, ARRAYSIZE(cls)) || wcscmp(cls, kPanelWindowClass) != 0) return TRUE;
        const auto rawPort = reinterpret_cast<uintptr_t>(GetPropW(hwnd, kPanelPortProp));
        const uint16_t port = (rawPort >= 1024 && rawPort <= 65535) ? static_cast<uint16_t>(rawPort) : 17581;
        if (port != c->targetPort) return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid && std::find(c->closedPids->begin(), c->closedPids->end(), pid) != c->closedPids->end()) {
            return TRUE;
        }
        if (PostMessageW(hwnd, WM_CLOSE, 0, 0)) {
            if (pid) c->closedPids->push_back(pid);
        } else if (GetLastError() == ERROR_ACCESS_DENIED) {
            c->accessDenied = true;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    if (accessDeniedOut) *accessDeniedOut = ctx.accessDenied;
}

bool hasPendingUnclosedPanel(const std::vector<DWORD>& closedPids) {
    std::lock_guard lock(panelLaunchMutex);
    pruneExitedPanelsLocked();
    for (const auto& entry : launchedPanels) {
        if (std::find(closedPids.begin(), closedPids.end(), entry.pid) == closedPids.end()) {
            return true;
        }
    }
    return false;
}

bool isPanelMutexPresent(uint16_t port) {
    std::wstring name = (port != 17581)
        ? (L"Local\\Farview.NativePanel." + std::to_wstring(port))
        : L"Local\\Farview.NativePanel";
    return isMutexPresent(name.c_str());
}

void finishClosingPanelForQuit() {
    if (!quitRequested) return;
    const uint16_t port = trayApiPort();
    auto needsWait = [&] {
        return hasPendingUnclosedPanel(quitClosedPanelPids) ||
               (quitClosedPanelPids.empty() && isPanelMutexPresent(port));
    };
    if (!needsWait()) return;
    const ULONGLONG deadline = GetTickCount64() + 3000;
    while (GetTickCount64() < deadline) {
        bool accessDenied = false;
        closeOpenPanelsForPort(port, quitClosedPanelPids, &accessDenied);
        if (accessDenied || !needsWait()) return;
        Sleep(25);
    }
    closeOpenPanelsForPort(port, quitClosedPanelPids);
    std::lock_guard lock(panelLaunchMutex);
    pruneExitedPanelsLocked();
    for (const auto& entry : launchedPanels) {
        if (std::find(quitClosedPanelPids.begin(), quitClosedPanelPids.end(), entry.pid) == quitClosedPanelPids.end()) {
            TerminateProcess(entry.process, 0);
        }
    }
}

LRESULT CALLBACK messages(HWND window, UINT msg, WPARAM w, LPARAM l) {
    if (taskbarCreatedMsg && msg == taskbarCreatedMsg) {
        Shell_NotifyIconW(NIM_ADD, &icon);
        return 0;
    }
    if (msg == msgStartupWarning) {
        std::wstring text;
        {
            std::lock_guard lock(startupWarningMutex);
            text = std::move(startupWarningText);
            startupWarningText.clear();
        }
        if (!quitting && !text.empty()) {
            MessageBoxW(window, text.c_str(), L"Farview", MB_ICONWARNING);
        }
        return 0;
    }
    if (msg == msgOpenPanel) { panel(); return 0; }
    if (msg == tray && l == WM_LBUTTONUP) { panel(); return 0; }
    if (msg == tray && l == WM_RBUTTONUP) {
        auto lang = tv::resolvedLanguage();
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, 1, tv::i18n::tr(lang, tv::i18n::Key::TrayOpen).c_str());
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, 3, L"Farview \u00B7 AGPL-3.0");
        AppendMenuW(menu, MF_STRING, 2, tv::i18n::tr(lang, tv::i18n::Key::TrayQuit).c_str());
        POINT pt{}; GetCursorPos(&pt); SetForegroundWindow(window);
        auto choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, window, nullptr);
        DestroyMenu(menu);
        if (choice == 1) panel();
        if (choice == 3) {
            MessageBoxW(nullptr,
                L"Farview is a modified version of TailRemote by Lewis Orton (changed December 2026).\n\n"
                L"Free software under the GNU AGPL-3.0, with no warranty. LICENSE, NOTICE.md and "
                L"THIRD_PARTY_LICENSES.md are in the install folder.\n\n"
                L"Original project: https://github.com/LewisOrton/tailremote",
                L"About Farview", MB_ICONINFORMATION);
        }
        if (choice == 2 && IsWindow(window)) {
            {
                std::lock_guard lock(panelLaunchMutex);
                quitting = true;
                quitRequested = true;
            }
            if (stopEvent) SetEvent(stopEvent);
            closeOpenPanelsForPort(trayApiPort(), quitClosedPanelPids);
            DestroyWindow(window);
        }
        return 0;
    }
    if (msg == WM_DESTROY) {
        quitting = true;
        if (stopEvent) SetEvent(stopEvent);
        Shell_NotifyIconW(NIM_DELETE, &icon);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window,msg,w,l);
}
}
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR args, int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    {
        int wargc = 0;
        if (LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc)) {
            if (wargc >= 2 && std::wstring_view(wargv[1]) == L"--read-clipboard-files") {
                LocalFree(wargv);
                return tv::Transfer::runReadClipboardFilesHelper();
            }
            if (wargc >= 2 && std::wstring_view(wargv[1]) == L"--setup") {
                LocalFree(wargv);
                return installer::runInstaller(instance, show);
            }
            if (wargc >= 2 && std::wstring_view(wargv[1]) == L"--panel") {
                LocalFree(wargv);
                return tv::runPanel(instance, args ? args : L"", show);
            }
            if (wargc >= 2 && std::wstring_view(wargv[1]) == L"--install-vdd") {
                std::vector<std::wstring> vargs;
                for (int i = 1; i < wargc; ++i) vargs.emplace_back(wargv[i]);
                LocalFree(wargv);
                return tv::vdd::runInstallVdd(vargs);
            }
            if (wargc >= 2 && std::wstring_view(wargv[1]) == L"--sync-firewall") {
                LocalFree(wargv);
                return tv::ensureFirewallRules() ? 0 : 1;
            }
            LocalFree(wargv);
        }
    }
    auto cliArgs = tv::commandLineArgs();
    if (tv::isCliCommand(cliArgs)) return tv::runCli(cliArgs, true);
    std::wstring_view arg(args ? args : L"");
    if (arg == L"--service") return tv::runService();
    if (arg == L"--install-service") return tv::installService();
    if (arg == L"--uninstall-service") return tv::uninstallService();
    if (arg == L"--start-service") return tv::startService();
    if (arg == L"--request-start-service") return tv::requestStartService();
    // Started elevated by the panel or CLI; see LanApproval.h.
    if (arg == L"--allow-direct") return tv::lan::setApproved(true) ? 0 : 1;
    if (tv::hostargs::ChildArgs child; tv::hostargs::parseChildArgs(arg, child)) {
        tv::allowHighTimerResolution();
        tv::setRemoteSasEvent(child.sasEvent);
        // Any local user can take this name first. Only another host, which runs as SYSTEM, is a
        // reason to exit; the listening port stays exclusive either way.
        HANDLE single = CreateMutexW(nullptr, FALSE, L"Global\\Farview.Host");
        const DWORD mutexError = GetLastError();
        if (single && mutexError == ERROR_ALREADY_EXISTS && ownedBySystemOrAdministrators(single)) {
            CloseHandle(single);
            return 0;
        }
        HANDLE stopEvt = child.stopEvent.empty()
            ? nullptr
            : OpenEventW(SYNCHRONIZE, FALSE, child.stopEvent.c_str());
        std::thread watcher([stopEvt] {
            if (!stopEvt) return;
            WaitForSingleObject(stopEvt, INFINITE);
            quitting = true;
            CloseHandle(stopEvt);
        });
        int result = 0;
        RoInitialize(RO_INIT_MULTITHREADED);
        std::string err;
        if (!tv::serve(*tv::sandboxNetwork(), false, quitting, nullptr, nullptr, nullptr, &err)) {
            OutputDebugStringA(err.c_str());
            result = 1;
        }
        RoUninitialize();
        quitting = true;
        if (watcher.joinable()) watcher.detach();
        if (single) CloseHandle(single);
        return result;
    }

    const bool managedService = tv::serviceManaged();
    const bool serviceMode = managedService || isServiceHostRunning();
    HANDLE hostSingle = nullptr;
    if (!serviceMode) {
        hostSingle = CreateMutexW(nullptr, FALSE, L"Local\\Farview.Host");
        const DWORD err = GetLastError();
        const bool hostExists = (hostSingle && err == ERROR_ALREADY_EXISTS) ||
                                (!hostSingle && err == ERROR_ACCESS_DENIED);
        if (!hostSingle && !hostExists) return 1;
        if (hostExists) {
            if (arg != L"--tray") requestOpenPanelOnExistingTray();
            if (hostSingle) CloseHandle(hostSingle);
            return 0;
        }
    }
    HANDLE traySingle = acquireTrayMutexWithHandoff(serviceMode, managedService, arg != L"--tray");
    if (!traySingle) {
        if (hostSingle) CloseHandle(hostSingle);
        return 0;
    }
    tv::ensureDefaultLaunchAtLogin();

    taskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");
    WNDCLASSW wc{};
    wc.lpfnWndProc = messages; wc.hInstance = instance; wc.lpszClassName = L"FarviewHost";
    RegisterClassW(&wc);
    HWND window = CreateWindowW(wc.lpszClassName, L"Farview", 0, 0,0,0,0,nullptr,nullptr,instance,nullptr);
    if (!window) {
        CloseHandle(traySingle);
        if (hostSingle) CloseHandle(hostSingle);
        return 1;
    }
    icon.hWnd = window; icon.uID = 1; icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    icon.uCallbackMessage = tray; icon.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    wcscpy_s(icon.szTip,L"Farview");
    Shell_NotifyIconW(NIM_ADD, &icon);
    stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    int result = 0;
    std::thread host;
    std::thread bridge;
    if (serviceMode) bridge = std::thread(tv::runWgcTrayBridgeServer, std::cref(quitting));
    if (!serviceMode) {
        host = std::thread([&]{
            RoInitialize(RO_INIT_MULTITHREADED);
            std::string err;
            if (!tv::serve(*tv::sandboxNetwork(), false, quitting, nullptr, nullptr, nullptr, &err)) {
                std::wstring text = tv::i18n::toWide(err);
                OutputDebugStringW(text.c_str());
                MessageBoxW(nullptr, text.c_str(), L"Farview", MB_ICONERROR);
                result = 1;
            }
            PostMessageW(window,WM_CLOSE,0,0);
            RoUninitialize();
        });
    }
    std::thread serviceStartup;
    const bool openPanel = (arg != L"--tray");
    if (serviceMode && (openPanel || managedService)) {
        serviceStartup = std::thread([openPanel, managedService, window] {
            const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            bool waitHost = true;
            if (managedService && !quitting) {
                auto sr = tv::ensureServiceRunning(openPanel, &quitting);
                if (sr.status == tv::ServiceStartStatus::InProgress ||
                    sr.status == tv::ServiceStartStatus::Cancelled ||
                    sr.status == tv::ServiceStartStatus::Failed) {
                    waitHost = false;
                }
                if (sr.status == tv::ServiceStartStatus::Failed && openPanel && !quitting && !sr.error.empty()) {
                    std::wstring text = tv::i18n::toWide(sr.error);
                    OutputDebugStringW(text.c_str());
                    {
                        std::lock_guard lock(startupWarningMutex);
                        startupWarningText = std::move(text);
                    }
                    PostMessageW(window, msgStartupWarning, 0, 0);
                }
            }
            if (openPanel && !quitting) {
                if (waitHost) waitForServiceHost(5000);
                if (!quitting) panel();
            }
            if (SUCCEEDED(hr)) CoUninitialize();
        });
    } else if (!serviceMode && openPanel) {
        panel();
    }
    MSG msg{}; while (GetMessageW(&msg,nullptr,0,0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    quitting = true;
    if (stopEvent) SetEvent(stopEvent);
    if (serviceStartup.joinable()) serviceStartup.join();
    finishClosingPanelForQuit();
    if (bridge.joinable()) bridge.join();
    if (host.joinable()) host.join();
    {
        std::lock_guard lock(panelLaunchMutex);
        for (auto& entry : launchedPanels) {
            if (entry.process) CloseHandle(entry.process);
        }
        launchedPanels.clear();
    }
    if (stopEvent) {
        CloseHandle(stopEvent);
        stopEvent = nullptr;
    }
    CloseHandle(traySingle);
    if (hostSingle) CloseHandle(hostSingle);
    return result;
}

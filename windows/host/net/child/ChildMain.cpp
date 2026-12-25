// FarviewNet.exe, started only by the host (net/SandboxLaunch.cpp):
//   FarviewNet.exe net3 <host pid> <section>
// The section holds the values of the pipe handles the host put in this process.
#include "../../media/TimerResolution.h"
#include "../HttpTypes.h"
#include "Child.h"
#include <winsock2.h>
#include <sddl.h>
#include <cwchar>
#include <mutex>
#include <thread>

namespace tv::netchild {
namespace {
std::mutex eventsMutex;
HANDLE eventsPipe = nullptr;

// Zero, or the Windows error that kept the pipes out of reach.
DWORD readPipes(const wchar_t* name, Pipes& pipes) {
    const HANDLE section = OpenFileMappingW(FILE_MAP_READ, FALSE, name);
    if (!section) return GetLastError();
    net::PipeTable table{};
    DWORD error = 0;
    if (const void* view = MapViewOfFile(section, FILE_MAP_READ, 0, 0, sizeof(table))) {
        std::memcpy(&table, view, sizeof(table));
        UnmapViewOfFile(view);
    } else {
        error = GetLastError();
    }
    CloseHandle(section);
    if (error) return error;
    if (table.magic != net::kPipeTableMagic || table.count != net::kChildPipes) return ERROR_INVALID_DATA;
    HANDLE handles[net::kChildPipes];
    for (size_t i = 0; i < net::kChildPipes; ++i) {
        handles[i] = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(table.handle[i]));
        if (!handles[i]) return ERROR_INVALID_DATA;
    }
    pipes.control = handles[0];
    pipes.media = handles[1];
    pipes.events = handles[2];
    for (size_t i = 0; i < net::kMaxChannels; ++i) {
        pipes.request[i] = handles[3 + 2 * i];
        pipes.response[i] = handles[4 + 2 * i];
    }
    return 0;
}

std::vector<uint8_t> tokenInfo(HANDLE token, TOKEN_INFORMATION_CLASS what) {
    DWORD size = 0;
    GetTokenInformation(token, what, nullptr, 0, &size);
    std::vector<uint8_t> out(size);
    if (!size || !GetTokenInformation(token, what, out.data(), size, &size)) out.clear();
    return out;
}

// Whether this process can get at the host: it must not be able to.
bool canOpenHost(DWORD pid) {
    for (const DWORD right : {PROCESS_VM_READ, PROCESS_VM_WRITE, PROCESS_VM_OPERATION, PROCESS_DUP_HANDLE,
                              PROCESS_CREATE_THREAD, PROCESS_CREATE_PROCESS}) {
        if (HANDLE h = OpenProcess(right, FALSE, pid)) {
            CloseHandle(h);
            return true;
        }
    }
    return false;
}

// What this process can see about its own confinement. The host checks the
// token itself; this is for its log.
void sendHello(DWORD hostPid, const std::string& problem) {
    uint32_t integrity = 0;
    bool systemSid = false;
    std::string account;
    HANDLE token = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        if (const auto user = tokenInfo(token, TokenUser); !user.empty()) {
            const auto* info = reinterpret_cast<const TOKEN_USER*>(user.data());
            char* text = nullptr;
            if (ConvertSidToStringSidA(info->User.Sid, &text)) {
                account = text;
                LocalFree(text);
            }
            systemSid = IsWellKnownSid(info->User.Sid, WinLocalSystemSid) != FALSE;
        }
        if (const auto label = tokenInfo(token, TokenIntegrityLevel); !label.empty()) {
            const auto* info = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(label.data());
            if (const auto* count = GetSidSubAuthorityCount(info->Label.Sid); count && *count)
                integrity = *GetSidSubAuthority(info->Label.Sid, *count - 1);
        }
        CloseHandle(token);
    }
    bool win32kLocked = false;
    PROCESS_MITIGATION_SYSTEM_CALL_DISABLE_POLICY policy{};
    if (GetProcessMitigationPolicy(GetCurrentProcess(), ProcessSystemCallDisablePolicy, &policy, sizeof(policy)))
        win32kLocked = policy.DisallowWin32kSystemCalls != 0;
    net::Writer w;
    w.u32(GetCurrentProcessId());
    w.u32(integrity);
    w.boolean(systemSid);
    w.boolean(canOpenHost(hostPid));
    w.boolean(win32kLocked);
    w.str(account);
    w.str(problem);
    sendEvent(net::Msg::Hello, 0, w.data());
}

// Whether this token can do the networking it is here for. A restriction that
// breaks it shows up now, so the host can try the next sandbox tier, and not at
// the first connection.
std::string selfTest() {
    for (const int type : {SOCK_STREAM, SOCK_DGRAM}) {
        const std::string kind = type == SOCK_STREAM ? "TCP" : "UDP";
        const SOCKET s = socket(AF_INET, type, 0);
        if (s == INVALID_SOCKET) return "cannot create a " + kind + " socket, error " + std::to_string(WSAGetLastError());
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        const bool ok = !bind(s, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) &&
                        (type != SOCK_STREAM || !listen(s, 1));
        const int error = WSAGetLastError();
        closesocket(s);
        if (!ok) return "cannot use a " + kind + " socket, error " + std::to_string(error);
    }
    return rtcSelfTest();
}

int run(int argc, wchar_t** argv) {
    if (argc != 4 || std::wcscmp(argv[1], L"net3") != 0) return 1;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    const DWORD hostPid = DWORD(wcstoul(argv[2], nullptr, 10));
    Pipes pipes;
    // There is nowhere to report this to but the exit code, which the host logs.
    if (const DWORD error = readPipes(argv[3], pipes)) return int(0xE0000000u | (error & 0xFFFF));
    eventsPipe = pipes.events;

    WSADATA data;
    const int wsa = WSAStartup(MAKEWORD(2, 2), &data);
    if (wsa) {
        sendHello(hostPid, "WSAStartup failed, error " + std::to_string(wsa));
        return 1;
    }
    sendHello(hostPid, selfTest());
    allowHighTimerResolution();
    preferFullSpeed();
    httpInit(pipes);

    std::thread([pipe = pipes.media] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        net::FrameHeader frame;
        std::vector<uint8_t> payload;
        net::FrameReader media(pipe, 64 * 1024);
        while (media.read(net::kMaxFromHost, frame, payload)) rtcMedia(frame.type, frame.id, payload);
        ExitProcess(0);
    }).detach();
    std::thread([] {
        for (;;) {
            Sleep(100);
            rtcTick();
        }
    }).detach();

    net::FrameHeader frame;
    std::vector<uint8_t> payload;
    net::FrameReader control(pipes.control, 16 * 1024);
    while (control.read(net::kMaxFromHost, frame, payload)) {
        net::Reader r(payload);
        if (frame.type == net::Msg::Listen) httpListen(frame.id, r);
        else if (frame.type == net::Msg::Unlisten) httpUnlisten(frame.id);
        else rtcControl(frame.type, frame.id, r);
    }
    // The host closed the pipe or is gone.
    return 0;
}
}  // namespace

void sendEvent(net::Msg type, uint32_t id, const void* data, size_t len) {
    std::lock_guard lock(eventsMutex);
    if (!net::writeFrame(eventsPipe, type, id, data, len)) ExitProcess(2);
}

void logLine(const std::string& text) {
    std::string clean = text.substr(0, 512);
    for (auto& c : clean)
        if (c < 32 || c > 126) c = ' ';
    sendEvent(net::Msg::Log, 0, clean.data(), clean.size());
}
}  // namespace tv::netchild

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    // CommandLineToArgvW would bring in shell32 and with it user32.
    ExitProcess(UINT(tv::netchild::run(__argc, __wargv)));
}

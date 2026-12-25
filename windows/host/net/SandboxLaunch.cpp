#include "SandboxLaunch.h"
#include "HostPolicy.h"
#include "NetLog.h"
#include "PipeIo.h"
#include "../ServiceIdentity.h"
#include <bcrypt.h>
#include <sddl.h>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace tv::net {
namespace {

// Named here because older headers lack some of them.
constexpr DWORD_PTR kAttributeMitigation = 0x00020007, kAttributeChildPolicy = 0x0002000E;
constexpr DWORD64 kMitigationBase = 0x01ull             // DEP
                                    | 1ull << 8         // force relocation
                                    | 1ull << 12        // terminate on heap corruption
                                    | 1ull << 16        // bottom-up ASLR
                                    | 1ull << 20        // high-entropy ASLR
                                    | 1ull << 24        // strict handle checks
                                    | 1ull << 32        // no extension point DLLs
                                    | 1ull << 48        // no untrusted fonts
                                    | 1ull << 52        // no images from the network
                                    | 1ull << 56;       // no low-integrity images
constexpr DWORD64 kMitigationLockdown = 1ull << 28      // no win32k system calls
                                        | 1ull << 36;   // no dynamic code

struct Handle {
    HANDLE h = nullptr;
    Handle() = default;
    explicit Handle(HANDLE value) : h(value) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { reset(); }
    void reset(HANDLE value = nullptr) {
        if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
        h = value;
    }
    HANDLE release() {
        HANDLE out = h;
        h = nullptr;
        return out;
    }
};

struct Sid {
    std::vector<BYTE> bytes;
    PSID get() { return bytes.data(); }
    bool empty() const { return bytes.empty(); }
    bool wellKnown(WELL_KNOWN_SID_TYPE type) {
        DWORD size = SECURITY_MAX_SID_SIZE;
        bytes.resize(size);
        if (!CreateWellKnownSid(type, nullptr, get(), &size)) bytes.clear();
        else bytes.resize(size);
        return !empty();
    }
    bool parse(const wchar_t* text) {
        PSID sid = nullptr;
        if (!ConvertStringSidToSidW(text, &sid)) return false;
        bytes.resize(GetLengthSid(sid));
        CopySid(DWORD(bytes.size()), get(), sid);
        LocalFree(sid);
        return true;
    }
    void copy(PSID sid) {
        bytes.resize(GetLengthSid(sid));
        CopySid(DWORD(bytes.size()), get(), sid);
    }
};

std::vector<BYTE> tokenInfo(HANDLE token, TOKEN_INFORMATION_CLASS what) {
    DWORD size = 0;
    GetTokenInformation(token, what, nullptr, 0, &size);
    std::vector<BYTE> out(size);
    if (!size || !GetTokenInformation(token, what, out.data(), size, &size)) out.clear();
    return out;
}

std::string sidText(PSID sid) {
    char* text = nullptr;
    if (!ConvertSidToStringSidA(sid, &text)) return {};
    std::string out = text;
    LocalFree(text);
    return out;
}

policy::TokenFacts inspect(HANDLE token) {
    policy::TokenFacts facts;
    const auto user = tokenInfo(token, TokenUser);
    const auto groups = tokenInfo(token, TokenGroups);
    const auto privileges = tokenInfo(token, TokenPrivileges);
    const auto label = tokenInfo(token, TokenIntegrityLevel);
    if (user.empty() || groups.empty() || privileges.empty() || label.empty()) return facts;
    facts.userSid = sidText(reinterpret_cast<const TOKEN_USER*>(user.data())->User.Sid);
    const auto* list = reinterpret_cast<const TOKEN_GROUPS*>(groups.data());
    for (DWORD i = 0; i < list->GroupCount; ++i) {
        const auto& group = list->Groups[i];
        if (!(group.Attributes & SE_GROUP_ENABLED) || (group.Attributes & SE_GROUP_USE_FOR_DENY_ONLY)) continue;
        if (IsWellKnownSid(group.Sid, WinLocalSystemSid)) facts.systemSidEnabled = true;
        if (IsWellKnownSid(group.Sid, WinBuiltinAdministratorsSid)) facts.adminsEnabled = true;
    }
    const auto* held = reinterpret_cast<const TOKEN_PRIVILEGES*>(privileges.data());
    for (DWORD i = 0; i < held->PrivilegeCount; ++i) {
        LUID luid = held->Privileges[i].Luid;
        char name[128];
        DWORD length = ARRAYSIZE(name);
        facts.privileges.push_back(LookupPrivilegeNameA(nullptr, &luid, name, &length) ? name : "unknown");
    }
    const auto* mandatory = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(label.data());
    const auto* count = GetSidSubAuthorityCount(mandatory->Label.Sid);
    if (count && *count) facts.integrity = *GetSidSubAuthority(mandatory->Label.Sid, *count - 1);
    facts.queried = !facts.userSid.empty();
    return facts;
}

// A primary token for the child. `system`: the host is the SYSTEM service.
bool buildToken(bool system, int tier, Handle& out, std::string& error) {
    auto fail = [&](const char* step) {
        error = std::string(step) + " failed, error " + std::to_string(GetLastError());
        return false;
    };
    constexpr DWORD kAccess =
        TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT | TOKEN_ADJUST_SESSIONID;
    Handle base;
    if (system) {
        if (!LogonUserW(L"LocalService", L"NT AUTHORITY", nullptr, LOGON32_LOGON_SERVICE, LOGON32_PROVIDER_DEFAULT,
                        &base.h))
            return fail("LogonUser(LocalService)");
    } else if (!OpenProcessToken(GetCurrentProcess(), kAccess, &base.h)) {
        return fail("OpenProcessToken");
    }

    Sid administrators, everyone, writeRestricted, unique, logon, user, localSystem, low;
    if (!administrators.wellKnown(WinBuiltinAdministratorsSid) || !everyone.wellKnown(WinWorldSid) ||
        !localSystem.wellKnown(WinLocalSystemSid) || !writeRestricted.parse(L"S-1-5-33") || !low.parse(L"S-1-16-4096"))
        return fail("creating SIDs");
    uint32_t random[4];
    if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(random), sizeof(random), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        return fail("BCryptGenRandom");
    // A SID that exists only for this launch: the child's own objects are its alone.
    const std::wstring name = L"S-1-5-21-" + std::to_wstring(random[0]) + L"-" + std::to_wstring(random[1]) + L"-" +
                              std::to_wstring(random[2]) + L"-" + std::to_wstring(random[3]);
    if (!unique.parse(name.c_str())) return fail("creating the launch SID");

    const auto baseUser = tokenInfo(base.h, TokenUser);
    if (baseUser.empty()) return fail("GetTokenInformation(TokenUser)");
    user.copy(reinterpret_cast<const TOKEN_USER*>(baseUser.data())->User.Sid);
    if (const auto groups = tokenInfo(base.h, TokenGroups); !groups.empty()) {
        const auto* list = reinterpret_cast<const TOKEN_GROUPS*>(groups.data());
        for (DWORD i = 0; i < list->GroupCount; ++i)
            if ((list->Groups[i].Attributes & SE_GROUP_LOGON_ID) == SE_GROUP_LOGON_ID) logon.copy(list->Groups[i].Sid);
    }

    SID_AND_ATTRIBUTES disable[] = {{administrators.get(), 0}};
    std::vector<SID_AND_ATTRIBUTES> restrict;
    if (tierRestrictsWrites(tier)) {
        restrict = {{everyone.get(), 0}, {writeRestricted.get(), 0}, {unique.get(), 0}};
        if (!logon.empty()) restrict.push_back({logon.get(), 0});
    }
    const DWORD flags = DISABLE_MAX_PRIVILEGE | (restrict.empty() ? 0 : 0x8 /* WRITE_RESTRICTED */);
    if (!CreateRestrictedToken(base.h, flags, ARRAYSIZE(disable), disable, 0, nullptr, DWORD(restrict.size()),
                               restrict.empty() ? nullptr : restrict.data(), &out.h))
        return fail("CreateRestrictedToken");

    // An elevated token's objects are owned by Administrators by default, which
    // this one may no longer use. Not a restriction, so failing only gets logged
    // (the child's self-test decides whether it can work).
    TOKEN_OWNER owner{user.get()};
    if (!SetTokenInformation(out.h, TokenOwner, &owner, sizeof(owner)))
        netLog("setting the default owner failed, error " + std::to_string(GetLastError()));

    std::vector<PSID> owners{localSystem.get(), user.get(), unique.get()};
    if (!logon.empty()) owners.push_back(logon.get());
    DWORD size = sizeof(ACL);
    for (PSID sid : owners) size += sizeof(ACCESS_ALLOWED_ACE) + GetLengthSid(sid);
    std::vector<BYTE> aclBytes((size + 3) & ~3u);
    auto* acl = reinterpret_cast<ACL*>(aclBytes.data());
    if (!InitializeAcl(acl, DWORD(aclBytes.size()), ACL_REVISION)) return fail("InitializeAcl");
    for (PSID sid : owners)
        if (!AddAccessAllowedAce(acl, ACL_REVISION, GENERIC_ALL, sid)) return fail("AddAccessAllowedAce");
    TOKEN_DEFAULT_DACL dacl{acl};
    if (!SetTokenInformation(out.h, TokenDefaultDacl, &dacl, DWORD(sizeof(dacl) + aclBytes.size())))
        return fail("setting the default DACL");

    TOKEN_MANDATORY_LABEL label{};
    label.Label.Sid = low.get();
    label.Label.Attributes = SE_GROUP_INTEGRITY;
    if (!SetTokenInformation(out.h, TokenIntegrityLevel, &label, DWORD(sizeof(label) + GetLengthSid(low.get()))))
        return fail("lowering integrity");

    if (system) {
        // Session 0 holds no interactive desktop, so nothing in it can be sent
        // input or window messages from here.
        DWORD session = 0;
        if (tierUsesHostSession(tier) && !ProcessIdToSessionId(GetCurrentProcessId(), &session))
            return fail("ProcessIdToSessionId");
        if (!SetTokenInformation(out.h, TokenSessionId, &session, sizeof(session))) return fail("setting the session");
    }
    return true;
}

// A section holding a PipeTable, named so that nothing else can guess it and
// readable by the child's user. Returns the host's writable view.
net::PipeTable* makePipeTable(HANDLE childToken, bool system, Handle& section, std::wstring& name, std::string& error) {
    auto fail = [&](const char* step) -> net::PipeTable* {
        error = std::string(step) + " failed, error " + std::to_string(GetLastError());
        return nullptr;
    };
    const auto user = tokenInfo(childToken, TokenUser);
    if (user.empty()) return fail("GetTokenInformation(TokenUser)");
    const std::string sid = sidText(reinterpret_cast<const TOKEN_USER*>(user.data())->User.Sid);
    if (sid.empty()) return fail("ConvertSidToStringSid");
    // SYSTEM everything; the child's user may map it for reading.
    const std::wstring sddl = L"D:P(A;;GA;;;SY)(A;;0x5;;;" + std::wstring(sid.begin(), sid.end()) + L")";
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr))
        return fail("describing the pipe table");
    struct Free {
        PSECURITY_DESCRIPTOR p;
        ~Free() { LocalFree(p); }
    } freeDescriptor{descriptor};
    uint8_t random[16];
    if (BCryptGenRandom(nullptr, random, sizeof(random), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        return fail("BCryptGenRandom");
    // The child may be in another session, so the service uses the global namespace.
    name = system ? L"Global\\Farview.Net." : L"Local\\Farview.Net.";
    for (const uint8_t b : random) {
        name.push_back(L"0123456789abcdef"[b >> 4]);
        name.push_back(L"0123456789abcdef"[b & 15]);
    }
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), descriptor, FALSE};
    section.reset(CreateFileMappingW(INVALID_HANDLE_VALUE, &attributes, PAGE_READWRITE, 0, sizeof(net::PipeTable),
                                     name.c_str()));
    if (!section.h) return fail("CreateFileMapping");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return fail("creating a new pipe table");
    void* view = MapViewOfFile(section.h, FILE_MAP_WRITE, 0, 0, sizeof(net::PipeTable));
    if (!view) return fail("MapViewOfFile");
    return static_cast<net::PipeTable*>(view);
}

bool makeJob(bool uiLimits, Handle& job, std::string& error) {
    job.reset(CreateJobObjectW(nullptr, nullptr));
    if (!job.h) {
        error = "CreateJobObject failed, error " + std::to_string(GetLastError());
        return false;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_ACTIVE_PROCESS |
                                              JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION |
                                              JOB_OBJECT_LIMIT_JOB_MEMORY;
    limits.BasicLimitInformation.ActiveProcessLimit = 1;
    limits.JobMemoryLimit = SIZE_T(512) * 1024 * 1024;
    if (!SetInformationJobObject(job.h, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        error = "setting job limits failed, error " + std::to_string(GetLastError());
        return false;
    }
    if (uiLimits) {
        JOBOBJECT_BASIC_UI_RESTRICTIONS ui{};
        ui.UIRestrictionsClass = 0xFF;  // Desktop, clipboard, atoms, handles, display and system settings.
        if (!SetInformationJobObject(job.h, JobObjectBasicUIRestrictions, &ui, sizeof(ui)))
            netLog("job UI restrictions unavailable, error " + std::to_string(GetLastError()));
    }
    return true;
}

// Waits for the child's first message.
bool readHello(SandboxChild& child, std::string& error) {
    const ULONGLONG deadline = GetTickCount64() + 20000;
    for (;;) {
        DWORD available = 0;
        if (!PeekNamedPipe(child.events, nullptr, 0, nullptr, &available, nullptr)) break;
        if (available >= kFrameHeader) {
            FrameHeader header;
            std::vector<uint8_t> payload;
            if (!readFrame(child.events, 4096, header, payload) || header.type != Msg::Hello ||
                !decodeHello(payload.data(), payload.size(), child.hello)) {
                error = "the network process sent an invalid greeting";
                return false;
            }
            return true;
        }
        if (WaitForSingleObject(child.process, 10) == WAIT_OBJECT_0 &&
            (!PeekNamedPipe(child.events, nullptr, 0, nullptr, &available, nullptr) || available < kFrameHeader))
            break;
        if (GetTickCount64() > deadline) {
            error = "the network process did not answer";
            return false;
        }
    }
    DWORD code = 0;
    WaitForSingleObject(child.process, 1000);
    GetExitCodeProcess(child.process, &code);
    char hex[16];
    std::snprintf(hex, sizeof(hex), "0x%08lX", code);
    error = std::string("the network process exited at startup with ") + hex;
    return false;
}

}  // namespace

void SandboxChild::terminate() {
    if (job) TerminateJobObject(job, 1);
    if (process) TerminateProcess(process, 1);
}

SandboxChild::~SandboxChild() {
    terminate();
    for (HANDLE h : {control, media, events, process, job})
        if (h) CloseHandle(h);
    for (size_t i = 0; i < kMaxChannels; ++i) {
        if (request[i]) CloseHandle(request[i]);
        if (response[i]) CloseHandle(response[i]);
    }
}

bool launchSandbox(const std::wstring& exe, int tier, SandboxChild& out, std::string& error) {
    static std::mutex launching;
    std::lock_guard lock(launching);
    const bool system = runningAsSystem();
    out.tier = tier;
    out.enforced = !sandboxPolicyIsAdvisory();
    auto fail = [&](const std::string& what) {
        error = what;
        return false;
    };
    auto failCode = [&](const char* step) {
        return fail(std::string(step) + " failed, error " + std::to_string(GetLastError()));
    };

    Handle token;
    std::string tokenError;
    if (!buildToken(system, tier, token, tokenError)) {
        if (out.enforced) return fail(tokenError);
        // Wine only: it has no accounts to switch to.
        netLog("test fixture: " + tokenError);
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ALL_ACCESS, &token.h)) return failCode("OpenProcessToken");
    }

    // The child's ends of the pipes: the only handles it is given. None of them
    // is inheritable, so no other process the host starts can pick one up.
    struct Ends {
        std::vector<HANDLE> handles;  // In PipeTable order; null once handed over.
        ~Ends() {
            for (HANDLE h : handles)
                if (h) CloseHandle(h);
        }
    } childEnds;
    auto pipe = [&](HANDLE& host, bool hostReads, DWORD buffer) {
        HANDLE read = nullptr, write = nullptr;
        if (!CreatePipe(&read, &write, nullptr, buffer)) return false;
        host = hostReads ? read : write;
        childEnds.handles.push_back(hostReads ? write : read);
        return true;
    };
    if (!pipe(out.control, false, 64 * 1024) || !pipe(out.media, false, 1024 * 1024) ||
        !pipe(out.events, true, 256 * 1024))
        return failCode("CreatePipe");
    // Room for the body chunks in a window (BodyFlow.h): a smaller pipe would hold
    // the writer until the reader had taken each one. Sizes are reservations, and
    // memory is used only for what is waiting.
    for (size_t i = 0; i < kMaxChannels; ++i) {
        if (!pipe(out.request[i], true, 128 * 1024) || !pipe(out.response[i], false, 128 * 1024))
            return failCode("CreatePipe");
    }
    Handle section;
    std::wstring sectionName;
    std::string tableError;
    struct View {
        net::PipeTable* table = nullptr;
        ~View() {
            if (table) UnmapViewOfFile(table);
        }
    } view{makePipeTable(token.h, system, section, sectionName, tableError)};
    if (!view.table) return fail(tableError);
    std::wstring command = L"\"" + exe + L"\" net3 " + std::to_wstring(GetCurrentProcessId()) + L" " + sectionName;

    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 2, 0, &size);
    std::vector<BYTE> attributeBytes(size);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributeBytes.data());
    if (!InitializeProcThreadAttributeList(attributes, 2, 0, &size)) return failCode("InitializeProcThreadAttributeList");
    struct DeleteAttributes {
        LPPROC_THREAD_ATTRIBUTE_LIST list;
        ~DeleteAttributes() { DeleteProcThreadAttributeList(list); }
    } deleteAttributes{attributes};
    DWORD64 mitigation = kMitigationBase | (tierLocksDown(tier) ? kMitigationLockdown : 0);
    DWORD childPolicy = 1;  // No child processes.
    if (!UpdateProcThreadAttribute(attributes, 0, kAttributeMitigation, &mitigation, sizeof(mitigation), nullptr,
                                   nullptr))
        return failCode("setting process mitigations");
    if (!UpdateProcThreadAttribute(attributes, 0, kAttributeChildPolicy, &childPolicy, sizeof(childPolicy), nullptr,
                                   nullptr))
        return failCode("forbidding child processes");

    // Nothing from the host's environment.
    wchar_t windows[MAX_PATH], system32[MAX_PATH];
    if (!GetSystemWindowsDirectoryW(windows, MAX_PATH) || !GetSystemDirectoryW(system32, MAX_PATH))
        return failCode("GetSystemDirectory");
    std::wstring environment;
    for (const std::wstring& entry : {L"SystemDrive=" + std::wstring(windows, 2), L"SystemRoot=" + std::wstring(windows),
                                      L"windir=" + std::wstring(windows)}) {
        environment += entry;
        environment.push_back(L'\0');
    }
    environment.push_back(L'\0');

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.lpAttributeList = attributes;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessAsUserW(token.h, exe.c_str(), command.data(), nullptr, nullptr, FALSE,
                              CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT |
                                  DETACHED_PROCESS,
                              environment.data(), system32, &si.StartupInfo, &pi))
        return failCode("CreateProcessAsUser");
    out.process = pi.hProcess;
    Handle thread(pi.hThread);

    Handle job;
    std::string jobError;
    if (!makeJob(true, job, jobError)) return fail(jobError);
    if (!AssignProcessToJobObject(job.h, out.process)) {
        // UI restrictions are refused inside some outer jobs.
        const DWORD first = GetLastError();
        if (!makeJob(false, job, jobError)) return fail(jobError);
        if (!AssignProcessToJobObject(job.h, out.process)) return failCode("AssignProcessToJobObject");
        netLog("job UI restrictions refused, error " + std::to_string(first));
    }
    out.job = job.release();

    // Check what was actually created, before it runs a single instruction.
    Handle childToken;
    policy::TokenFacts facts;
    if (OpenProcessToken(out.process, TOKEN_QUERY, &childToken.h)) facts = inspect(childToken.h);
    out.account = facts.userSid;
    out.integrity = facts.integrity;
    if (const auto problem = policy::tokenProblem(facts, system); !problem.empty()) {
        if (out.enforced) return fail("refusing to run the network process: " + problem);
        netLog("test fixture: ignoring that " + problem);
    }
    // Only now does it get its pipes. Moving rather than copying them means its
    // death breaks them.
    view.table->magic = kPipeTableMagic;
    view.table->count = uint32_t(kChildPipes);
    for (size_t i = 0; i < childEnds.handles.size(); ++i) {
        HANDLE theirs = nullptr;
        const HANDLE ours = std::exchange(childEnds.handles[i], nullptr);
        // DUPLICATE_CLOSE_SOURCE closes ours even when this fails.
        if (!DuplicateHandle(GetCurrentProcess(), ours, out.process, &theirs, 0, FALSE,
                             DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE))
            return failCode("giving the network process its pipes");
        view.table->handle[i] = uint64_t(reinterpret_cast<uintptr_t>(theirs));
    }
    if (ResumeThread(thread.h) == DWORD(-1)) return failCode("ResumeThread");

    if (!readHello(out, error)) return false;
    if (!out.hello.problem.empty()) {
        if (out.enforced) return fail("network process: " + out.hello.problem);
        netLog("test fixture: ignoring that the network process " + out.hello.problem);
    }
    if (out.hello.systemSid || out.hello.parentOpened) {
        const std::string problem = out.hello.systemSid ? "it runs as SYSTEM" : "it can open the host process";
        if (out.enforced) return fail("refusing to run the network process: " + problem);
        netLog("test fixture: ignoring that " + problem);
    }
    return true;
}

}  // namespace tv::net

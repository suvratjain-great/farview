#include "Host.h"
#include "net/HostNetwork.h"
#include <windows.h>
#include <roapi.h>
#include <iostream>
#include <string_view>
#include <thread>
// <web> <files> [<local key path>] [--enforce] [--lan-approval=<file>]
int wmain(int argc, wchar_t** argv) {
    if (argc < 3) return 2;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    RoInitialize(RO_INIT_MULTITHREADED);
    std::atomic_bool quitting = false;
    tv::HostTestOptions options;
    options.webDirOverride = argv[1];
    options.transferDirectory = argv[2];
    for (int i = 3; i < argc; ++i) {
        const std::wstring_view arg = argv[i];
        constexpr std::wstring_view approval = L"--lan-approval=";
        if (arg == L"--enforce") options.enforceAccessPolicy = true;
        else if (arg.starts_with(approval))
            options.lanApproved = [file = std::wstring(arg.substr(approval.size()))] {
                return GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES;
            };
        else options.localKeyPath = arg;
    }
    options.listening = [](int port) { std::cout << port << std::endl; };
    std::thread input([&] { std::string line; std::getline(std::cin, line); quitting = true; });
    std::string err;
    if (!tv::serve(*tv::sandboxNetwork(), true, quitting, nullptr, nullptr, &options, &err)) {
        std::cerr << err << std::endl;
        std::exit(1);
    }
    input.join();
    RoUninitialize();
}

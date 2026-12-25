// The production routes on a loopback port, for tests/transfer_bench.py: through
// FarviewNet.exe as in the product, or with --in-process as the single-process
// product this forks from had it. A test fixture, not part of the product.
//
//   transfer-bench-host <web dir> <files dir> <local key file> [--in-process]
#include "Host.h"
#include "InProcessHttp.h"
#include "net/HostNetwork.h"
#include <windows.h>
#include <roapi.h>
#include <iostream>
#include <string_view>
#include <thread>

namespace {
class InProcessNetwork final : public tv::HostNetwork {
public:
    std::shared_ptr<tv::http::Transport> transport(bool) override { return tv::http::inProcessTransport(); }
    std::vector<tv::NetProcessInfo> processes() override { return {}; }
};
}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 4) return 2;
    RoInitialize(RO_INIT_MULTITHREADED);
    std::atomic_bool quitting = false;
    tv::HostTestOptions options;
    options.webDirOverride = argv[1];
    options.transferDirectory = argv[2];
    options.localKeyPath = argv[3];
    options.listening = [](int port) { std::cout << port << std::endl; };
    std::shared_ptr<tv::HostNetwork> network;
    if (argc > 4 && std::wstring_view(argv[4]) == L"--in-process") network = std::make_shared<InProcessNetwork>();
    else network = tv::sandboxNetwork();
    std::thread input([&] { std::string line; std::getline(std::cin, line); quitting = true; });
    std::string err;
    if (!tv::serve(*network, true, quitting, nullptr, nullptr, &options, &err)) {
        std::cerr << err << std::endl;
        std::exit(1);
    }
    input.join();
    RoUninitialize();
}

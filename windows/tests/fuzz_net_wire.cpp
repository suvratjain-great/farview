// libFuzzer harness for everything the host decodes from its network process:
//   clang++ -std=c++20 -g -O1 -fsanitize=fuzzer,address,undefined -I windows/host \
//       windows/tests/fuzz_net_wire.cpp -o fuzz_net_wire && ./fuzz_net_wire -max_len=200000
#include "net/HostPolicy.h"
#include "net/Wire.h"
#include <cstdlib>

using namespace tv;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!size) return 0;
    const uint8_t which = data[0];
    ++data;
    --size;
    switch (which % 7) {
    case 0: {
        net::RequestHead h;
        if (net::decodeRequestHead(data, size, h)) {
            // What is accepted stays within the limits the host relies on.
            size_t total = h.path.size();
            for (const auto* list : {&h.headers, &h.params})
                for (const auto& [k, v] : *list) total += k.size() + v.size();
            if (total > net::kMaxFieldBytes || h.headers.size() > net::kMaxFields || h.path.empty() ||
                h.path[0] != '/')
                std::abort();
            policy::localKeyMayUse(h.method, h.path);
            policy::thisMachineMayUse(h.method, h.path);
        }
        break;
    }
    case 1: {
        net::Offered o;
        if (net::decodeOffered(data, size, o) &&
            (o.answer.size() > net::kMaxAnswer || o.stats.fmtp.size() > 127 || o.stats.profileLevelId.size() > 15))
            std::abort();
        break;
    }
    case 2: {
        net::Hello h;
        net::decodeHello(data, size, h);
        break;
    }
    case 3:
        net::isPlausibleDataChannelMessage(data, size);
        break;
    case 4: {
        net::Reader r(data, size);
        net::RtcStats s;
        net::readStats(r, s);
        break;
    }
    case 5: {
        std::string token;
        if (policy::readTokenBody({reinterpret_cast<const char*>(data), size}, token) && token.size() > 512)
            std::abort();
        break;
    }
    default: {
        if (size < net::kFrameHeader) break;
        uint8_t raw[net::kFrameHeader];
        std::memcpy(raw, data, sizeof(raw));
        net::FrameHeader h;
        if (net::decodeHeader(raw, net::kMaxEventFromNet, h) && h.length > net::kMaxEventFromNet) std::abort();
        break;
    }
    }
    return 0;
}

// libFuzzer harness for the host's buffered reader of its network process's
// pipes: on any byte stream it yields what reading frame by frame yields.
//   clang++ -std=c++20 -g -O1 -fsanitize=fuzzer,address,undefined
//       -I windows/tests/ipc_bench/posix -I windows/host
//       windows/tests/fuzz_frame_reader.cpp -o fuzz_frame_reader && ./fuzz_frame_reader -max_len=30000
#include "net/PipeIo.h"
#include <cstdlib>

using namespace tv::net;

namespace {
// A pipe holding `data`, its write end closed.
HANDLE filled(const uint8_t* data, size_t size) {
    int fds[2];
    if (pipe(fds) || (size && write(fds[1], data, size) != ssize_t(size))) std::abort();
    close(fds[1]);
    return shimHandle(fds[0]);
}
}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 1 || size > 60'000) return 0;  // Within a pipe's buffer.
    const size_t capacity = data[0] * size_t(data[0]) / 4;
    ++data;
    --size;
    const HANDLE plain = filled(data, size), buffered = filled(data, size);
    FrameReader reader(buffered, capacity);
    FrameHeader a, b;
    std::vector<uint8_t> first, second;
    for (;;) {
        const bool one = readFrame(plain, 20'000, a, first);
        const bool two = reader.read(20'000, b, second);
        if (one != two) std::abort();
        if (!one) break;
        if (a.length != b.length || a.type != b.type || a.id != b.id || first != second) std::abort();
    }
    close(shimFd(plain));
    close(shimFd(buffered));
    return 0;
}

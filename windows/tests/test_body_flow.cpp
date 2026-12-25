// The pieces the two processes move data with: the body windows, the buffered
// frame reader and the timing histogram. On Linux, under sanitizers:
//   g++ -std=c++20 -Wall -Wextra -fsanitize=address,undefined -pthread
//       -I windows/tests/ipc_bench/posix -I windows/host windows/tests/test_body_flow.cpp
#include "net/BodyFlow.h"
#include "net/Durations.h"
#include "net/PipeIo.h"
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <random>
#include <thread>

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

using namespace tv::net;

static void testSendWindow() {
    for (unsigned size = 1; size <= 5; ++size) {
        std::deque<Ack> acks;
        unsigned sent = 0, read = 0;
        auto take = [&] {
            CHECK(!acks.empty());  // Never waits for an answer to something not sent.
            const Ack ack = acks.front();
            acks.pop_front();
            ++read;
            return ack;
        };
        SendWindow window(size);
        for (int i = 0; i < 20; ++i) {
            CHECK(window.open(take));
            ++sent;
            acks.push_back(Ack::Accepted);
            CHECK(sent - read <= size);
        }
        CHECK(window.drain(take) && acks.empty() && read == sent);
        CHECK(window.drain(take));  // Nothing owed: nothing is read.
    }
    // A refusal stops the sender, and every answer is still collected.
    for (unsigned size = 1; size <= 4; ++size) {
        std::deque<Ack> acks;
        unsigned sent = 0, read = 0;
        auto take = [&] {
            const Ack ack = acks.front();
            acks.pop_front();
            ++read;
            return ack;
        };
        SendWindow window(size);
        while (window.open(take)) {
            acks.push_back(++sent >= 3 ? Ack::Refused : Ack::Accepted);
            CHECK(sent < 20);
        }
        CHECK(sent == 3 + size - 1);  // The refused one and what was on its way.
        CHECK(!window.drain(take) && acks.empty() && read == sent);
        CHECK(!window.open(take));
    }
    // A broken pipe ends the waiting.
    SendWindow window(2);
    auto broken = [] { return Ack::Broken; };
    CHECK(window.open(broken) && window.open(broken));
    CHECK(!window.open(broken) && !window.drain(broken));
}

static void testReceiveWindow() {
    for (unsigned size = 1; size <= 4; ++size) {
        ReceiveWindow window(size);
        for (int i = 0; i < 50; ++i) CHECK(window.arrived());
        window.refuse();
        for (unsigned i = 0; i + 1 < size; ++i) CHECK(window.arrived());
        CHECK(!window.arrived() && !window.arrived() && window.refused());
    }
}

static void testDurations() {
    Durations d;
    CHECK(d.percentile(50) == 0 && d.worst() == 0 && d.count() == 0);
    for (int i = 0; i < 90; ++i) d.add(450);
    for (int i = 0; i < 10; ++i) d.add(20'500);
    CHECK(d.count() == 100 && d.percentile(50) == 500 && d.percentile(90) == 500);
    CHECK(d.percentile(95) == 21'000 && d.worst() == 20'500);
    d.add(7'000'000);
    CHECK(d.percentile(100) == 7'000'000);
    CHECK(d.summary().find("median 0.5 ms") != std::string::npos);
}

// Frames of every size arrive as written, however the reads fall.
static void testFrameReader(size_t capacity) {
    HANDLE in = nullptr, out = nullptr;
#ifdef _WIN32
    CHECK(CreatePipe(&in, &out, nullptr, 4096));
#else
    int fds[2];
    CHECK(pipe(fds) == 0);
    in = shimHandle(fds[0]);
    out = shimHandle(fds[1]);
#endif
    std::mt19937 random(unsigned(capacity) + 1);
    std::vector<std::vector<uint8_t>> frames;
    for (int i = 0; i < 400; ++i) {
        const size_t sizes[] = {0, 1, 10, capacity > 13 ? capacity - 13 : 2, capacity, capacity + 1, 70'000};
        const size_t size = i % 3 ? random() % 200 : sizes[random() % std::size(sizes)];
        std::vector<uint8_t> payload(size);
        for (auto& b : payload) b = uint8_t(random());
        frames.push_back(std::move(payload));
    }
    std::thread writer([&] {
        for (size_t i = 0; i < frames.size(); ++i) CHECK(writeFrame(out, Msg::DcMessage, uint32_t(i), frames[i]));
#ifdef _WIN32
        CloseHandle(out);
#else
        close(shimFd(out));
#endif
    });
    FrameReader reader(in, capacity);
    FrameHeader header;
    std::vector<uint8_t> payload;
    for (size_t i = 0; i < frames.size(); ++i) {
        CHECK(reader.read(100'000, header, payload));
        CHECK(header.id == i && header.type == Msg::DcMessage && payload == frames[i]);
    }
    CHECK(!reader.read(100'000, header, payload));  // The writer is gone.
    writer.join();
    // Beyond the limit, and a reserved byte that is not zero.
#ifdef _WIN32
    CloseHandle(in);
    CHECK(CreatePipe(&in, &out, nullptr, 4096));
#else
    close(shimFd(in));
    CHECK(pipe(fds) == 0);
    in = shimHandle(fds[0]);
    out = shimHandle(fds[1]);
#endif
    CHECK(writeFrame(out, Msg::Ping, 0, frames[0].data(), 0) && writeFrame(out, Msg::Log, 0, "12345", 5));
    FrameReader strict(in, capacity);
    CHECK(strict.read(4, header, payload) && header.type == Msg::Ping);
    CHECK(!strict.read(4, header, payload));
#ifdef _WIN32
    CloseHandle(in);
    CloseHandle(out);
#else
    close(shimFd(in));
    close(shimFd(out));
#endif
}

int main() {
    testSendWindow();
    testReceiveWindow();
    testDurations();
    for (const size_t capacity : {size_t(1), size_t(12), size_t(13), size_t(64), size_t(4096), size_t(65536)})
        testFrameReader(capacity);
    std::puts("body flow tests passed");
    return 0;
}

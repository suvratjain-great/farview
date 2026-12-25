// What the split into two processes costs on the data paths, measured on Linux
// with the product's own framing, writer queue and flow control over POSIX
// pipes (posix/windows.h). Linux pipes, scheduler and timers are not Windows':
// compare the rows with each other, not with a PC.
//
//   g++ -std=c++20 -O2 -pthread -I windows/tests/ipc_bench/posix -I windows/host
//       windows/tests/ipc_bench/bench.cpp -o ipc_bench && ./ipc_bench
//
// "before" rows use the framing and stop-and-wait of the first split; "after"
// rows what the product uses now. The single-process product this forks from
// hands all of this over with function calls.
#include "net/BodyFlow.h"
#include "net/PipeWriter.h"
#include <algorithm>
#include <arpa/inet.h>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fcntl.h>
#include <functional>
#include <netinet/in.h>
#include <string>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <vector>

using namespace tv::net;

namespace {

uint64_t nowNs() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1'000'000'000ull + uint64_t(t.tv_nsec);
}
struct Usage {
    double cpuUs;
    long switches;
};
Usage usage(int who) {
    rusage r{};
    getrusage(who, &r);
    return {double(r.ru_utime.tv_sec + r.ru_stime.tv_sec) * 1e6 + double(r.ru_utime.tv_usec + r.ru_stime.tv_usec),
            r.ru_nvcsw + r.ru_nivcsw};
}
struct Pipe {
    HANDLE read, write;
};
Pipe makePipe(size_t buffer) {
    int fds[2];
    if (pipe(fds)) std::exit(1);
    fcntl(fds[1], F_SETPIPE_SZ, int(buffer));
    return {shimHandle(fds[0]), shimHandle(fds[1])};
}
void shut(HANDLE h) { close(shimFd(h)); }

double pick(std::vector<double>& v, double q) {
    std::sort(v.begin(), v.end());
    return v.empty() ? 0 : v[size_t(q * double(v.size() - 1))];
}

// One-way messages from this process to a child, paced like the real traffic so
// that the reader has gone to sleep before each one. `queued` sends through the
// writer thread (media, host to network process); otherwise the caller writes
// (input events, network process to host).
void oneWay(const char* name, size_t size, int count, int perSecond, bool queued, bool buffered) {
    const Pipe data = makePipe(1024 * 1024), back = makePipe(4096);
    const pid_t child = fork();
    if (!child) {
        shut(data.write);
        shut(back.read);
        std::vector<double> latency;
        FrameHeader header;
        std::vector<uint8_t> payload;
        FrameReader reader(data.read, 64 * 1024);
        shimReads = 0;
        while (buffered ? reader.read(kMaxFromHost, header, payload)
                        : readFrame(data.read, kMaxFromHost, header, payload)) {
            uint64_t sent;
            std::memcpy(&sent, payload.data(), 8);
            latency.push_back(double(nowNs() - sent) / 1000.0);
        }
        const Usage u = usage(RUSAGE_SELF);
        const double out[5] = {pick(latency, 0.5), pick(latency, 0.95), pick(latency, 1.0), u.cpuUs,
                               double(shimReads.load()) / double(std::max<size_t>(1, latency.size()))};
        writeBytes(back.write, out, sizeof(out));
        _exit(0);
    }
    shut(data.read);
    shut(back.write);
    PipeWriter writer;
    std::thread thread;
    if (queued) thread = std::thread([&] { writer.run(data.write); });
    std::vector<uint8_t> payload(size, 0x5A);
    const Usage before = usage(RUSAGE_SELF);
    auto due = std::chrono::steady_clock::now();
    for (int i = 0; i < count; ++i) {
        due += std::chrono::microseconds(1'000'000 / perSecond);
        std::this_thread::sleep_until(due);
        const uint64_t stamp = nowNs();
        std::memcpy(payload.data(), &stamp, 8);
        auto frame = makeFrame(Msg::MediaVideo, 1, payload.data(), payload.size());
        if (queued) writer.pushVideo(std::move(frame));
        else writeBytes(data.write, frame.data(), frame.size());
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    if (queued) {
        writer.close();
        thread.join();
    }
    const Usage after = usage(RUSAGE_SELF);
    shut(data.write);
    double out[5];
    if (!readBytes(back.read, out, sizeof(out))) std::exit(1);
    shut(back.read);
    waitpid(child, nullptr, 0);
    // The sending process's CPU time includes building the message, which the
    // single process did not have to do either.
    std::printf("  %-34s %8.1f %8.1f %9.1f   %7.1f   %.2f\n", name, out[0], out[1], out[2],
                (after.cpuUs - before.cpuUs + out[3]) / count, out[4]);
}

// A loopback TCP connection whose far end is read as fast as it comes.
struct Sink {
    int socket = -1;
    std::thread drain;
    Sink() {
        const int listener = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t length = sizeof(address);
        if (bind(listener, reinterpret_cast<sockaddr*>(&address), length) || listen(listener, 1) ||
            getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length))
            std::exit(1);
        socket = ::socket(AF_INET, SOCK_STREAM, 0);
        if (connect(socket, reinterpret_cast<sockaddr*>(&address), length)) std::exit(1);
        const int peer = accept(listener, nullptr, nullptr);
        close(listener);
        drain = std::thread([peer] {
            std::vector<char> buffer(1 << 16);
            while (recv(peer, buffer.data(), buffer.size(), 0) > 0) {}
            close(peer);
        });
    }
    ~Sink() {
        close(socket);
        drain.join();
    }
    bool sendAll(const uint8_t* p, size_t n) {
        while (n) {
            const ssize_t sent = ::send(socket, p, n, 0);
            if (sent <= 0) return false;
            p += sent;
            n -= size_t(sent);
        }
        return true;
    }
};

// A body crossing from one process to the other: each chunk is acknowledged once
// the receiver has passed it on, with `window` of them on their way. Response
// bodies go on to a socket; request bodies are written to a file (/dev/null).
void body(const char* name, size_t total, size_t chunk, unsigned window, size_t pipeBuffer, bool toSocket,
          bool buffered) {
    const Pipe data = makePipe(pipeBuffer), acks = makePipe(pipeBuffer);
    const Usage childrenBefore = usage(RUSAGE_CHILDREN);
    const pid_t child = fork();
    if (!child) {
        shut(data.write);
        shut(acks.read);
        {
            std::unique_ptr<Sink> sink;
            if (toSocket) sink = std::make_unique<Sink>();
            const int null = open("/dev/null", O_WRONLY);
            FrameHeader header;
            std::vector<uint8_t> payload;
            FrameReader reader(data.read, 4096);
            while (buffered ? reader.read(kMaxFromHost, header, payload)
                            : readFrame(data.read, kMaxFromHost, header, payload)) {
                const bool ok = sink ? sink->sendAll(payload.data(), payload.size())
                                     : write(null, payload.data(), payload.size()) == ssize_t(payload.size());
                const uint8_t flag = ok ? 1 : 0;
                if (!writeFrame(acks.write, Msg::ReqAck, 0, &flag, 1)) break;
            }
        }
        _exit(0);
    }
    shut(data.read);
    shut(acks.write);
    std::vector<uint8_t> payload(chunk, 0x5A);
    FrameReader reader(acks.read, 4096);
    FrameHeader header;
    std::vector<uint8_t> answer;
    auto ack = [&] {
        if (!(buffered ? reader.read(64, header, answer) : readFrame(acks.read, 64, header, answer)))
            return Ack::Broken;
        return answer.size() == 1 && answer[0] ? Ack::Accepted : Ack::Refused;
    };
    const Usage before = usage(RUSAGE_SELF);
    const uint64_t start = nowNs();
    SendWindow flow(window);
    for (size_t sent = 0; sent < total; sent += chunk) {
        if (!flow.open(ack) || !writeFrame(data.write, Msg::ResData, 0, payload.data(), payload.size())) std::exit(1);
    }
    if (!flow.drain(ack)) std::exit(1);
    const double seconds = double(nowNs() - start) / 1e9;
    const Usage after = usage(RUSAGE_SELF);
    shut(data.write);
    shut(acks.read);
    waitpid(child, nullptr, 0);
    const Usage children = usage(RUSAGE_CHILDREN);
    const double mib = double(total) / (1024 * 1024);
    std::printf("  %-44s %8.0f   %8.1f   %8.1f\n", name, mib / seconds,
                (after.cpuUs - before.cpuUs + children.cpuUs - childrenBefore.cpuUs) / mib,
                double(after.switches - before.switches + children.switches - childrenBefore.switches) / mib);
}

}  // namespace

int main(int argc, char** argv) {
    const bool quick = argc > 1 && std::string(argv[1]) == "quick";
    const int seconds = quick ? 2 : 5;
    std::printf("handoff to the other process        median us    95%% us  worst us   CPU us/msg  reads/msg\n");
    for (const bool buffered : {false, true}) {
        const std::string tag = buffered ? "after,  " : "before, ";
        std::printf(" %s\n", tag.c_str());
        oneWay((tag + "video 33 KB at 60/s").c_str(), 33 * 1024, 60 * seconds, 60, true, buffered);
        oneWay((tag + "video 200 KB at 60/s").c_str(), 200 * 1024, 60 * seconds, 60, true, buffered);
        oneWay((tag + "key frame 1 MB at 5/s").c_str(), 1024 * 1024, 5 * seconds, 5, true, buffered);
        oneWay((tag + "audio 340 B at 50/s").c_str(), 340, 50 * seconds, 50, true, buffered);
        oneWay((tag + "input event 10 B at 125/s").c_str(), 10, 125 * seconds, 125, false, buffered);
    }
    // What the writer thread adds: the same message written by the caller, which
    // the host may not do, as it would then wait on a process it does not trust.
    std::printf(" for comparison\n");
    oneWay("after,  video 33 KB, no writer thread", 33 * 1024, 60 * seconds, 60, false, true);
    const size_t total = (quick ? 64 : 256) * size_t(1024 * 1024);
    std::printf("\nfile bodies                                     MiB/s    CPU us/MiB   switches/MiB\n");
    body("download, before: 64 KB, 1 on the way", total, 64 * 1024, 1, 16 * 1024, true, false);
    body("download, after:  64 KB, 2 on the way", total, 64 * 1024, kResponseWindow, 128 * 1024, true, true);
    body("upload,   before: 16 KB, 1 on the way", total, 16 * 1024, 1, 16 * 1024, false, false);
    body("upload,   after:  64 KB, 4 on the way", total, 64 * 1024, kRequestWindow, 128 * 1024, false, true);
    body("upload,   after, a slow trickle: 16 KB, 4", total, 16 * 1024, kRequestWindow, 128 * 1024, false, true);
    return 0;
}

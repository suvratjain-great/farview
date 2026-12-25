#pragma once
// Not the Windows header: just enough of it, over POSIX pipes, to compile
// host/net/PipeIo.h and PipeWriter.h on Linux (ipc_bench and test_body_flow).
// Counts the reads and writes made.
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <unistd.h>

typedef void* HANDLE;
typedef uint32_t DWORD;
typedef int BOOL;

inline std::atomic<uint64_t> shimReads{0}, shimWrites{0};
inline int shimFd(HANDLE h) { return int(reinterpret_cast<intptr_t>(h)); }
inline HANDLE shimHandle(int fd) { return reinterpret_cast<HANDLE>(intptr_t(fd)); }

inline BOOL ReadFile(HANDLE h, void* data, DWORD len, DWORD* got, void*) {
    ssize_t n;
    do n = read(shimFd(h), data, len);
    while (n < 0 && errno == EINTR);
    shimReads.fetch_add(1, std::memory_order_relaxed);
    *got = n > 0 ? DWORD(n) : 0;
    return n > 0;
}
inline BOOL WriteFile(HANDLE h, const void* data, DWORD len, DWORD* wrote, void*) {
    ssize_t n;
    do n = write(shimFd(h), data, len);
    while (n < 0 && errno == EINTR);
    shimWrites.fetch_add(1, std::memory_order_relaxed);
    *wrote = n > 0 ? DWORD(n) : 0;
    return n >= 0;
}

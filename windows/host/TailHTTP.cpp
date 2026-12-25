#include "TailHTTP.h"
#include "WinFs.h"
#include <algorithm>

namespace tv::http {
namespace {
using View = std::string_view;
// The largest body any buffered route accepts (a clipboard).
constexpr size_t kMaxBufferedBody = 4 * 1024 * 1024;

bool match(View pattern, Request& r) {
    auto pos = pattern.find('{');
    if (pos == pattern.npos) return pattern == r.path;
    View path(r.path);
    auto suffix = pattern.substr(pattern.find('}', pos) + 1);
    if (!path.starts_with(pattern.substr(0, pos))) return false;
    path.remove_prefix(pos);
    if (!path.ends_with(suffix)) return false;
    path.remove_suffix(suffix.size());
    if (path.empty() || path.find('/') != path.npos) return false;
    if (pattern.substr(pos).starts_with("{session}") && path.find_first_not_of("0123456789abcdefABCDEF-") != path.npos) return false;
    r.segment = path;
    return true;
}
} // namespace

TransferPacer& globalTransferPacer() {
    static TransferPacer pacer;
    return pacer;
}

uint64_t TransferPacer::monotonicNowNs() {
    static const uint64_t freq = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f.QuadPart > 0 ? static_cast<uint64_t>(f.QuadPart) : 1ull;
    }();
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const uint64_t ticks = static_cast<uint64_t>(now.QuadPart);
    const uint64_t sec = ticks / freq;
    const uint64_t rem = ticks % freq;
    return sec * 1'000'000'000ull + (rem * 1'000'000'000ull) / freq;
}

void TransferPacer::sessionStarted() {
    std::lock_guard lock(mutex_);
    ++activeSessions_;
}

void TransferPacer::sessionEnded() {
    std::lock_guard lock(mutex_);
    if (activeSessions_ > 0) --activeSessions_;
    if (activeSessions_ == 0) {
        capBytesPerSec_.store(0, std::memory_order_release);
        clock_ = {};
    }
}

void TransferPacer::noteCongestion() {
    const uint64_t now = monotonicNowNs();
    std::lock_guard lock(mutex_);
    if (activeSessions_ <= 0) return;
    const uint64_t cap = capBytesPerSec_.load(std::memory_order_relaxed);
    const uint64_t next = tr_pacer_congest(&clock_, cap, now);
    if (next != cap) capBytesPerSec_.store(next, std::memory_order_release);
}

uint64_t TransferPacer::reserveDeadlineNs(size_t bytes) {
    if (bytes == 0 || capBytesPerSec_.load(std::memory_order_acquire) == 0) {
        return 0;
    }
    const uint64_t now = monotonicNowNs();
    std::lock_guard lock(mutex_);
    const uint64_t cap = capBytesPerSec_.load(std::memory_order_relaxed);
    uint64_t next = cap;
    const uint64_t deadline = tr_pacer_reserve(&clock_, &next, now, bytes);
    if (next != cap) capBytesPerSec_.store(next, std::memory_order_release);
    return deadline;
}

void TransferPacer::pace(size_t bytes, const std::atomic<bool>* abort) {
    const uint64_t target = reserveDeadlineNs(bytes);
    if (target == 0) {
        return;
    }
    const uint64_t sliceNs = abort ? TR_PACER_ABORT_SLICE_NS : TR_PACER_MAX_WAIT_NS;
    for (;;) {
        if (abort && abort->load(std::memory_order_relaxed)) {
            return;
        }
        const uint64_t now = monotonicNowNs();
        if (now >= target || capBytesPerSec_.load(std::memory_order_acquire) == 0) {
            return;
        }
        const uint64_t waitNs = std::min(sliceNs, target - now);
        if (waitNs < TR_PACER_MIN_WAIT_NS) {
            return;
        }
        Sleep(static_cast<DWORD>(waitNs / 1'000'000ull));
    }
}

void Response::set_content(std::string data, std::string type) {
    provider = {};
    body = std::move(data);
    set_header("Content-Type", std::move(type));
}
bool Response::file(HANDLE raw, std::string type) {
    if (!raw || raw == INVALID_HANDLE_VALUE) return false;
    std::shared_ptr<void> handle(raw, [](void* h) { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); });
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(raw, &sz) || sz.QuadPart < 0) return false;
    fileSize = static_cast<uint64_t>(sz.QuadPart);
    set_header("Content-Type", std::move(type));
    const std::atomic<bool>* abort = stopFlag;
    provider = [handle, size=fileSize, abort](const Sink& sink) {
        char buf[65536];
        const bool paceTransfer = size >= (256ull * 1024);
        for (auto left = size; left;) {
            if (abort && abort->load(std::memory_order_relaxed)) return false;
            DWORD want = static_cast<DWORD>(std::min<uint64_t>(sizeof(buf), left));
            DWORD got = 0;
            if (!ReadFile(handle.get(), buf, want, &got, nullptr) || got == 0) return false;
            if (paceTransfer) {
                globalTransferPacer().pace(got, abort);
                if (abort && abort->load(std::memory_order_relaxed)) return false;
            }
            if (!sink(buf, got)) return false;
            left -= got;
        }
        return true;
    };
    return true;
}
bool Response::file(const std::wstring& path, std::string type) {
    HANDLE raw = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    return file(raw, std::move(type));
}
void Server::mount(const std::wstring& path) {
    root = fs::canonicalPath(path);
}

void Server::dispatch(Request& req, Exchange& exchange) {
    Response res;
    res.stopFlag = &stopping_;
    const bool chunked = req.has_header("transfer-encoding");
    bool consumed = !chunked && !req.contentLength;
    bool close = false;
    uint64_t received = 0;
    // Whatever delivers the body, it is never longer than the request declared.
    auto readBody = [&](const Sink& sink, bool deadline) {
        if (consumed) return true;
        consumed = exchange.readBody(
            [&](const char* p, size_t n) {
                received += n;
                return (chunked || received <= req.contentLength) && sink(p, n);
            },
            deadline);
        return consumed;
    };
    const ContentReader read = [&](const Sink& sink) { return readBody(sink, false); };
    if (!pre || pre(req, res) == HandlerResponse::Unhandled) {
        const auto method = req.method == "HEAD" ? std::string("GET") : req.method;
        auto route = routes.end();
        if (res.authorized && !exchange.admit(res.client)) {
            res.status = 503;
            res.set_header("Retry-After", "5");
            close = true;
        } else if ((route = std::find_if(routes.begin(), routes.end(), [&](const Route& r) {
                        return r.method == method && match(r.path, req);
                    })) == routes.end()) {
            if (method == "GET") return exchange.serveStatic(res.headers, root);
            res.status = 404;
        } else if (route->stream) {
            route->stream(req, res, read);
        } else {
            bool ok = (method == "GET");
            if (!ok) {
                ok = readBody(
                    [&](const char* p, size_t n) {
                        if (n > kMaxBufferedBody - req.body.size()) return false;
                        req.body.append(p, n);
                        return true;
                    },
                    true);
            }
            if (ok) route->handler(req, res);
            else res.status = 400;
        }
    }
    ReplyHead head{res.status, close, res.provider ? res.fileSize : res.body.size(), std::move(res.headers)};
    bool ok = exchange.sendHead(head);
    if (ok && req.method != "HEAD") {
        if (res.provider) ok = res.provider([&](const char* p, size_t n) { return exchange.sendData(p, n); });
        else if (!res.body.empty()) ok = exchange.sendData(res.body.data(), res.body.size());
    }
    exchange.finish(ok);
}

Server::Server(std::shared_ptr<Transport> transport) : transport_(std::move(transport)) {
    // The rest of the process relies on this too.
    WSADATA data;
    wsaOk_ = (WSAStartup(MAKEWORD(2, 2), &data) == 0);
}
Server::~Server() {
    stop();
    // Returns once no handler can still be running.
    transport_->serve();
    if (wsaOk_) WSACleanup();
}
int Server::bind(const char* address, int port) {
    if (!wsaOk_) return -1;
    stopping_.store(false, std::memory_order_release);
    return transport_->listen(address, port, privatePeersOnly_,
                              [this](Request& req, Exchange& exchange) { dispatch(req, exchange); });
}
void Server::stop() {
    stopping_.store(true, std::memory_order_release);
    transport_->stop();
}
} // namespace tv::http

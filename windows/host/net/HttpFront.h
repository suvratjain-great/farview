#pragma once
// The socket side of the HTTP server: accepting, parsing, framing, static files
// and connection limits. It decides nothing about who may do what; each parsed
// request goes to `dispatch`. In the product this runs only in the sandboxed
// network process (it is not linked into the host).
//
// The caller has initialised Winsock.
#include "../ConnectionSlots.h"
#include "HttpTypes.h"
#include <winsock2.h>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <utility>
#include <vector>

namespace tv::http {

class HttpFront {
public:
    // With `privatePeersOnly`, connections from other addresses are closed unread.
    HttpFront(Dispatch dispatch, bool privatePeersOnly);
    ~HttpFront();
    // Binds and listens. Returns the port, or -1.
    int bind(const char* address, int port);
    // Accepts until stop(); returns once every connection has ended.
    void run();
    void stop();

private:
    void serve(SOCKET s, uint64_t id, const std::string& peer, int port);
    void closeWorker(uint64_t id);
    const Dispatch dispatch_;
    const bool privatePeersOnly_;
    SOCKET listener_ = INVALID_SOCKET;
    std::mutex mutex_;
    std::condition_variable done_;
    std::vector<std::pair<uint64_t, SOCKET>> workers_;
    ConnectionSlots slots_;
};

}  // namespace tv::http

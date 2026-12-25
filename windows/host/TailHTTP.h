#pragma once
// The host's side of its HTTP servers: routes, handlers and replies. No socket
// is read here. Requests arrive already parsed from a Transport; in the product
// that is the sandboxed network process (net/NetSandbox.h).
#include "net/HttpTypes.h"
#include "../../shared/transfer_pacer.h"
#include <winsock2.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tv::http {
class TransferPacer {
public:
    void sessionStarted();
    void sessionEnded();
    void noteCongestion();
    uint64_t reserveDeadlineNs(size_t bytes);
    void pace(size_t bytes, const std::atomic<bool>* abort = nullptr);

private:
    static uint64_t monotonicNowNs();

    std::atomic<uint64_t> capBytesPerSec_{0};
    std::mutex mutex_;
    int activeSessions_ = 0;
    tr_pacer_clock_t clock_{};
};

TransferPacer& globalTransferPacer();

struct Response {
    int status = 200;
    Fields headers;
    std::string body;
    uint64_t fileSize{};
    std::function<bool(const Sink&)> provider;
    const std::atomic<bool>* stopFlag = nullptr;
    // Set by the pre-routing handler once the request is authenticated; its
    // connection is then never closed to make room for another. `client` names
    // who is behind it (empty: the local machine).
    bool authorized = false;
    std::string client;
    void set_header(std::string key, std::string value) { headers[std::move(key)] = std::move(value); }
    void set_content(std::string data, std::string type);
    bool file(const std::wstring& path, std::string type);
    bool file(HANDLE handle, std::string type);
};

// One listening socket and the requests that arrive on it.
class Transport {
public:
    virtual ~Transport() = default;
    // Binds and listens. Returns the port, or -1. Nothing is dispatched before
    // serve(). With `privatePeersOnly`, other addresses are refused unread.
    virtual int listen(const std::string& address, int port, bool privatePeersOnly, Dispatch dispatch) = 0;
    // Dispatches until stop(); returns once no request is in progress.
    virtual void serve() = 0;
    virtual void stop() = 0;
    // Why listen() failed, if it knows.
    virtual std::string error() const { return {}; }
};

class Server {
public:
    enum class HandlerResponse { Handled, Unhandled };
    using Handler = std::function<void(const Request&, Response&)>;
    using StreamHandler = std::function<void(const Request&, Response&, const ContentReader&)>;
    using PreRoute = std::function<HandlerResponse(const Request&, Response&)>;
    explicit Server(std::shared_ptr<Transport> transport);
    ~Server();
    bool wsaOk() const { return wsaOk_; }
    void Get(std::string path, Handler h) { routes.push_back({"GET", std::move(path), std::move(h), {}}); }
    void Delete(std::string path, Handler h) { routes.push_back({"DELETE", std::move(path), std::move(h), {}}); }
    void Post(std::string path, Handler h) { routes.push_back({"POST", std::move(path), std::move(h), {}}); }
    void Post(std::string path, StreamHandler h) { routes.push_back({"POST", std::move(path), {}, std::move(h)}); }
    void set_pre_routing_handler(PreRoute h) { pre = std::move(h); }
    void set_private_peers_only(bool only) { privatePeersOnly_ = only; }
    void mount(const std::wstring& path);
    int bind_to_any_port(const char* address) { return bind(address, 0); }
    bool bind_to_port(const char* address, int port) { return bind(address, port) > 0; }
    std::string bind_error() const { return transport_->error(); }
    void listen_after_bind() { transport_->serve(); }
    void stop();
private:
    struct Route { std::string method, path; Handler handler; StreamHandler stream; };
    int bind(const char*, int);
    void dispatch(Request& req, Exchange& exchange);
    const std::shared_ptr<Transport> transport_;
    std::wstring root;
    std::vector<Route> routes;
    PreRoute pre;
    bool privatePeersOnly_ = false;
    bool wsaOk_ = false;
    std::atomic<bool> stopping_{false};
};
} // namespace tv::http

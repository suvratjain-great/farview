#pragma once
// What the socket front of the HTTP server (which parses network bytes) and the
// route handlers (which decide what to do) say to each other. In the product
// they are in different processes: net/HttpFront in the sandbox, TailHTTP in
// the host.
#include "../SmallContainers.h"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace tv::http {

using Fields = tv::FlatMap<std::string, std::string>;
using Sink = std::function<bool(const char*, size_t)>;
using ContentReader = std::function<bool(const Sink&)>;

inline std::string lowerAscii(std::string_view text) {
    std::string result(text);
    for (auto& c : result)
        if (c >= 'A' && c <= 'Z') c = char(c + ('a' - 'A'));
    return result;
}

struct Request {
    std::string method, path, segment, body, remote_addr;
    int remote_port{};
    uint64_t contentLength{};
    Fields headers, params;  // Header names are lower case.
    bool has_header(std::string_view key) const { return headers.contains(lowerAscii(key)); }
    std::string get_header_value(std::string_view key) const {
        auto it = headers.find(lowerAscii(key));
        return it == headers.end() ? std::string() : it->second;
    }
    bool has_param(const std::string& key) const { return params.contains(key); }
    std::string get_param_value(const std::string& key) const {
        auto it = params.find(key);
        return it == params.end() ? std::string() : it->second;
    }
};

struct ReplyHead {
    int status = 200;
    bool close = false;
    uint64_t length = 0;  // Of the body, sent or not (HEAD).
    Fields headers;
};

// One request's connection, as the route handlers see it. Every exchange ends
// with exactly one serveStatic() or finish().
class Exchange {
public:
    virtual ~Exchange() = default;
    // The request is authenticated: protect its connection, within `client`'s
    // share. False if there is no room.
    virtual bool admit(const std::string& client) = 0;
    // The request body, in order. False if it did not arrive whole. With
    // `deadline`, the whole body must arrive within 30 seconds.
    virtual bool readBody(const Sink& sink, bool deadline) = 0;
    // Answer with the file under `root` that the request's path names, or 404.
    virtual void serveStatic(const Fields& headers, const std::wstring& root) = 0;
    virtual bool sendHead(const ReplyHead& head) = 0;
    virtual bool sendData(const char* data, size_t len) = 0;
    virtual void finish(bool ok) = 0;
};

using Dispatch = std::function<void(Request&, Exchange&)>;

}  // namespace tv::http

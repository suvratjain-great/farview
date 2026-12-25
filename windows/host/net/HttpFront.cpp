#include "HttpFront.h"
#include "Wire.h"
#include "../NetPolicy.h"
#include "../WinFs.h"
#include <ws2tcpip.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <thread>

namespace tv::http {
namespace {
using View = std::string_view;
constexpr size_t headerLimit = 65536;
View trim(View s) {
    auto first = s.find_first_not_of(" \t");
    return first == s.npos ? View{} : s.substr(first, s.find_last_not_of(" \t") - first + 1);
}
View take(View& s, char delim) {
    auto i = s.find(delim);
    auto part = s.substr(0, i);
    s = i == s.npos ? View{} : s.substr(i + 1);
    return part;
}
bool field(View line, View& key, View& value) {
    if (line.find(':') == line.npos) return false;
    key = take(line, ':');
    value = trim(line);
    return net::isHttpToken(key) && net::isText(value, true);
}
bool number(View text, uint64_t& n, int base) {
    if (text.empty()) return false;
    auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), n, base);
    return ec == std::errc{} && end == text.data() + text.size();
}
bool decode(View input, std::string& out, bool query) {
    for (size_t i = 0; i < input.size(); ++i) {
        unsigned char c = input[i];
        if (c == '%') {
            uint64_t byte;
            if (input.size()-i < 3 || !number(input.substr(i+1, 2), byte, 16)) return false;
            c = static_cast<unsigned char>(byte);
            i += 2;
        } else if (query && c == '+') c = ' ';
        if (c < 32 || c == 127) return false;
        out += char(c);
    }
    return true;
}
bool writeAll(SOCKET socket, View data) {
    while (!data.empty()) {
        int n = send(socket, data.data(), int(std::min<size_t>(65536, data.size())), 0);
        if (n <= 0) return false;
        data.remove_prefix(n);
    }
    return true;
}

// A connection owns its buffer across every header, body and subsequent request.
struct Input {
    SOCKET socket;
    // An upload crosses to the host in pieces no larger than this.
    std::array<char, 65536> buffer;
    View pending;
    ULONGLONG headerDeadline = 0;
    bool setRecvTimeout(DWORD ms) {
        return setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char*>(&ms), sizeof(ms)) == 0;
    }
    bool refill() {
        if (!pending.empty()) return true;
        if (headerDeadline) {
            ULONGLONG now = GetTickCount64();
            if (now >= headerDeadline) return false;
            DWORD rem = DWORD(std::min<ULONGLONG>(30000, headerDeadline - now));
            if (rem == 0) rem = 1;
            setRecvTimeout(rem);
        }
        int n = recv(socket, buffer.data(), int(buffer.size()), 0);
        if (n <= 0) return false;
        pending = View(buffer.data(), n);
        return true;
    }
    int line(std::string& out, size_t& budget) {
        out.clear();
        while (refill()) {
            auto lf = pending.find('\n');
            auto n = lf == pending.npos ? pending.size() : lf + 1;
            if (n > budget) return 431;
            budget -= n;
            out.append(pending.substr(0, n));
            pending.remove_prefix(n);
            if (lf != View::npos) {
                if (!out.ends_with("\r\n")) return 400;
                out.resize(out.size()-2);
                return 200;
            }
        }
        return 0;
    }
    bool bytes(uint64_t count, const Sink& consume) {
        while (count) {
            if (!refill()) return false;
            size_t n = size_t(std::min<uint64_t>(count, pending.size()));
            if (!consume(pending.data(), n)) return false;
            pending.remove_prefix(n);
            count -= n;
        }
        return true;
    }
    bool chunks(const Sink& consume) {
        std::string s;
        for (;;) {
            size_t budget = headerLimit;
            if (line(s, budget) != 200) return false;
            uint64_t n;
            auto semi = View(s).find(';');
            View sizePart = View(s).substr(0, semi);
            while (!sizePart.empty() && (sizePart.back() == ' ' || sizePart.back() == '\t')) sizePart.remove_suffix(1);
            if (!number(sizePart, n, 16)) return false;
            if (semi != View::npos) {
                View ext = View(s).substr(semi + 1);
                bool inQuotes = false, escaped = false;
                for (unsigned char c : ext) {
                    if (c == 0 || c == '\r' || c == '\n' || (c < 0x20 && c != '\t') || c == 0x7f) return false;
                    if (inQuotes) {
                        if (escaped) escaped = false;
                        else if (c == '\\') escaped = true;
                        else if (c == '"') inQuotes = false;
                    } else if (c == '"') {
                        inQuotes = true;
                    }
                }
                if (inQuotes) return false;
            }
            if (!n) {
                View k, v;
                while (line(s, budget) == 200) {
                    if (s.empty()) return true;
                    if (!field(s, k, v)) return false;
                }
                return false;
            }
            if (!bytes(n, consume)) return false;
            budget = 2;
            if (line(s, budget) != 200 || !s.empty()) return false;
        }
    }
};

int headers(Input& in, Request& req) {
    size_t budget = headerLimit;
    std::string s;
    in.headerDeadline = 0;
    in.setRecvTimeout(30000);
    if (!in.refill()) return 0;
    in.headerDeadline = GetTickCount64() + 30000;
    struct DeadlineReset {
        Input& in;
        ~DeadlineReset() { in.headerDeadline = 0; in.setRecvTimeout(30000); }
    } reset{in};
    int status = in.line(s, budget);
    if (status != 200) return status;
    View start(s);
    req.method = take(start, ' ');
    auto target = take(start, ' ');
    // The limits below are those the host enforces on what it receives.
    if (start != "HTTP/1.1" || req.method.size() > 32 || !net::isHttpToken(req.method) || !target.starts_with('/') ||
        !decode(take(target, '?'), req.path, false)) return 400;
    while (!target.empty()) {
        auto pair = take(target, '&');
        std::string key, value;
        if (!decode(take(pair, '='), key, true) || !decode(pair, value, true)) return 400;
        req.params.try_emplace(std::move(key), std::move(value));
        if (req.params.size() > net::kMaxFields) return 431;
    }
    bool haveLength = false;
    while ((status = in.line(s, budget)) == 200 && !s.empty()) {
        View k, v;
        if (!field(s, k, v)) return 400;
        auto key = lowerAscii(k);
        if (key == "content-length") {
            for (;;) {
                auto comma = v.find(',');
                uint64_t n;
                if (!number(trim(take(v, ',')), n, 10) || (haveLength && n != req.contentLength)) return 400;
                haveLength = true;
                req.contentLength = n;
                if (comma == v.npos) break;
            }
            req.headers[key] = std::to_string(req.contentLength);
        } else {
            auto [it, inserted] = req.headers.try_emplace(key, v);
            if (!inserted) {
                if (key == "host" || key == "transfer-encoding") return 400;
                it->second += ", ";
                it->second += v;
            }
        }
        if (req.headers.size() > net::kMaxFields) return 431;
    }
    if (status != 200) return status;
    if (req.has_header("host")) {
        std::string h = req.get_header_value("host");
        if (h.empty()) return 400;
        for (unsigned char c : h) {
            if (c <= 0x20 || c == 0x7f || c == '/' || c == '\\' || c == '@' || c == '?' || c == '#') return 400;
        }
    }
    if (req.has_header("transfer-encoding") &&
        (haveLength || lowerAscii(req.get_header_value("transfer-encoding")) != "chunked")) return 400;
    return 200;
}

bool closeRequested(const Request& req) {
    auto value = lowerAscii(req.get_header_value("connection"));
    View list(value);
    while (!list.empty()) if (trim(take(list, ',')) == "close") return true;
    return false;
}
std::string formatHead(ReplyHead& head, bool close) {
    bool hasCacheControl = false;
    for (const auto& [k, _] : head.headers) {
        if (lowerAscii(k) == "cache-control") { hasCacheControl = true; break; }
    }
    if (!hasCacheControl) head.headers["Cache-Control"] = "no-store";
    head.headers["X-Content-Type-Options"] = "nosniff";
    head.headers["X-Frame-Options"] = "DENY";
    head.headers["Content-Length"] = std::to_string(head.length);
    if (close) head.headers["Connection"] = "close";
    std::string out = "HTTP/1.1 " + std::to_string(head.status) + " \r\n";
    for (const auto& [k, v] : head.headers) out += k + ": " + v + "\r\n";
    out += "\r\n";
    return out;
}
void lingerClose(SOCKET s) {
    shutdown(s, SD_SEND);
    DWORD ms = 100;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ms), sizeof(ms));
    char buf[8192];
    auto deadline = GetTickCount64() + ms;
    while (GetTickCount64() < deadline && recv(s, buf, sizeof(buf), 0) > 0) {}
}

// The file `path` names under `root`, or an invalid handle.
HANDLE openStatic(const std::wstring& root, const std::string& path, std::string& type) {
    if (root.empty() || path.empty()) return INVALID_HANDLE_VALUE;
    View rest(path);
    rest.remove_prefix(1);
    if (rest.empty()) rest = "index.html";
    std::wstring file = root;
    while (!rest.empty()) {
        auto part = take(rest, '/');
        if (part.empty() || part == "." || part == ".." || part.ends_with('.') || part.ends_with(' ') ||
            part.find_first_of("\\:*?\"<>|") != part.npos) return INVALID_HANDLE_VALUE;
        int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, part.data(), int(part.size()), nullptr, 0);
        if (wlen <= 0) return INVALID_HANDLE_VALUE;
        std::wstring wpart(wlen, L'\0');
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, part.data(), int(part.size()), wpart.data(), wlen) <= 0)
            return INVALID_HANDLE_VALUE;
        file = fs::join(file, wpart);
    }
    file = fs::canonicalPath(file);
    if (file.empty() || !fs::isRegularFile(file)) return INVALID_HANDLE_VALUE;
    if (!fs::isPathWithinRoot(file, root)) return INVALID_HANDLE_VALUE;
    std::string ext;
    for (wchar_t c : fs::extension(file)) {
        if (c < 0x80) ext.push_back(static_cast<char>(c));
        else { ext.clear(); break; }
    }
    static const Fields types{{".html","text/html"},{".js","text/javascript"},{".css","text/css"},
                              {".webp","image/webp"},{".png","image/png"},{".svg","image/svg+xml"},
                              {".json","application/json"}};
    auto it = types.find(lowerAscii(ext));
    type = it == types.end() ? "application/octet-stream" : it->second;
    return CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
}

class SocketExchange final : public Exchange {
public:
    SocketExchange(SOCKET s, Input& input, const Request& req, std::function<bool(const std::string&)> admit)
        : s_(s), input_(input), req_(req), path_(req.path), admit_(std::move(admit)),
          chunked_(req.has_header("transfer-encoding")), head_(req.method == "HEAD"),
          expect_(lowerAscii(req.get_header_value("expect"))), length_(req.contentLength) {
        consumed_ = !chunked_ && !req.contentLength;
        close_ = closeRequested(req);
    }
    bool admit(const std::string& client) override { return admit_(client); }
    bool readBody(const Sink& sink, bool deadline) override {
        if (consumed_) return true;
        if (!expect_.empty() && !writeAll(s_, "HTTP/1.1 100 Continue\r\n\r\n")) return false;
        if (deadline) input_.headerDeadline = GetTickCount64() + 30000;
        consumed_ = chunked_ ? input_.chunks(sink) : input_.bytes(length_, sink);
        if (deadline) {
            input_.headerDeadline = 0;
            input_.setRecvTimeout(30000);
        }
        return consumed_;
    }
    void serveStatic(const Fields& extra, const std::wstring& root) override {
        ReplyHead head;
        head.headers = extra;
        std::string type;
        HANDLE file = openStatic(root.empty() ? root : fs::canonicalPath(root), path_, type);
        LARGE_INTEGER size{};
        if (file == INVALID_HANDLE_VALUE || !GetFileSizeEx(file, &size) || size.QuadPart < 0) {
            if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
            head.status = 404;
            sendHead(head);
            finish(true);
            return;
        }
        head.length = uint64_t(size.QuadPart);
        head.headers["Content-Type"] = type;
        bool ok = sendHead(head);
        std::vector<char> buf(head_ ? 0 : 65536);
        for (uint64_t left = head.length; ok && !head_ && left;) {
            DWORD got = 0;
            const DWORD want = DWORD(std::min<uint64_t>(buf.size(), left));
            ok = ReadFile(file, buf.data(), want, &got, nullptr) && got && sendData(buf.data(), got);
            left -= got;
        }
        CloseHandle(file);
        finish(ok);
    }
    bool sendHead(const ReplyHead& reply) override {
        if (sentHead_) return failed_ = true, false;
        sentHead_ = true;
        ReplyHead head = reply;
        close_ = close_ || head.close || !consumed_;
        // Written together with a small first block of the body.
        pending_ = formatHead(head, close_);
        return true;
    }
    bool sendData(const char* data, size_t len) override {
        if (!sentHead_ || failed_) return false;
        if (head_) return true;
        if (!pending_.empty() && len <= 16384) {
            pending_.append(data, len);
            return flush();
        }
        if (!flush() || !writeAll(s_, {data, len})) failed_ = true;
        return !failed_;
    }
    void finish(bool ok) override {
        flush();
        if (!ok || !sentHead_) failed_ = true;
        finished_ = true;
    }
    // Whether another request may be read from this connection.
    bool reusable() const { return finished_ && !failed_ && !close_; }
    // Whether the reply went out whole, so the close can be graceful.
    bool complete() const { return finished_ && !failed_; }

private:
    bool flush() {
        if (!pending_.empty()) {
            if (!writeAll(s_, pending_)) failed_ = true;
            pending_.clear();
        }
        return !failed_;
    }
    SOCKET s_;
    Input& input_;
    const Request& req_;
    const std::string path_;
    std::function<bool(const std::string&)> admit_;
    const bool chunked_, head_;
    const std::string expect_;
    const uint64_t length_;
    bool consumed_ = false, close_ = false, sentHead_ = false, finished_ = false, failed_ = false;
    std::string pending_;
};
} // namespace

HttpFront::HttpFront(Dispatch dispatch, bool privatePeersOnly)
    : dispatch_(std::move(dispatch)), privatePeersOnly_(privatePeersOnly) {}

HttpFront::~HttpFront() {
    stop();
    std::unique_lock lock(mutex_);
    done_.wait(lock, [&] { return workers_.empty(); });
}

void HttpFront::serve(SOCKET s, uint64_t id, const std::string& peer, int port) {
    Input input{s, {}, {}};
    for (;;) {
        Request req;
        req.remote_addr = peer;
        req.remote_port = port;
        const int status = headers(input, req);
        if (!status) break;
        {
            std::lock_guard lock(mutex_);
            slots_.running(id);
        }
        const auto expect = lowerAscii(req.get_header_value("expect"));
        if (status != 200 || (!expect.empty() && expect != "100-continue")) {
            ReplyHead head;
            head.status = status != 200 ? status : 417;
            writeAll(s, formatHead(head, true));
            lingerClose(s);
            break;
        }
        SocketExchange exchange(s, input, req, [this, id](const std::string& client) {
            std::lock_guard lock(mutex_);
            return slots_.authorize(id, client);
        });
        dispatch_(req, exchange);
        if (!exchange.reusable()) {
            if (exchange.complete()) lingerClose(s);
            break;
        }
        std::lock_guard lock(mutex_);
        slots_.idle(id);
    }
}

int HttpFront::bind(const char* address, int port) {
    addrinfo hints{}, *ai = nullptr;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;
    if (getaddrinfo(address, std::to_string(port).c_str(), &hints, &ai)) return -1;
    std::lock_guard lock(mutex_);
    SOCKET s = socket(ai->ai_family, SOCK_STREAM, IPPROTO_TCP);
    BOOL exclusive = TRUE;
    sockaddr_storage bound{};
    int len = sizeof(bound);
    int result = -1;
    if (s != INVALID_SOCKET && listener_ == INVALID_SOCKET &&
        !setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<char*>(&exclusive), sizeof(exclusive)) &&
        !::bind(s, ai->ai_addr, int(ai->ai_addrlen)) && !listen(s, SOMAXCONN) &&
        !getsockname(s, reinterpret_cast<sockaddr*>(&bound), &len)) {
        listener_ = s;
        result = ntohs(bound.ss_family == AF_INET ? reinterpret_cast<sockaddr_in*>(&bound)->sin_port
                                                  : reinterpret_cast<sockaddr_in6*>(&bound)->sin6_port);
    } else if (s != INVALID_SOCKET) closesocket(s);
    freeaddrinfo(ai);
    return result;
}

void HttpFront::run() {
    std::unique_lock lock(mutex_);
    while (listener_ != INVALID_SOCKET) {
        SOCKET listening = listener_;
        lock.unlock();
        sockaddr_storage addr{};
        int len = sizeof(addr);
        SOCKET s = accept(listening, reinterpret_cast<sockaddr*>(&addr), &len);
        int acceptErr = (s == INVALID_SOCKET) ? WSAGetLastError() : 0;
        lock.lock();
        if (s == INVALID_SOCKET) {
            if (listener_ == INVALID_SOCKET) break;
            if (acceptErr == WSAECONNRESET || acceptErr == WSAEINTR ||
                acceptErr == WSAEWOULDBLOCK || acceptErr == WSAEMFILE || acceptErr == WSAENOBUFS) {
                if (acceptErr == WSAEMFILE || acceptErr == WSAENOBUFS) Sleep(10);
                continue;
            }
            break;
        }
        if (listener_ == INVALID_SOCKET) { closesocket(s); continue; }
        char host[NI_MAXHOST], service[NI_MAXSERV];
        if (getnameinfo(reinterpret_cast<const sockaddr*>(&addr), len, host, sizeof(host),
                        service, sizeof(service), NI_NUMERICHOST | NI_NUMERICSERV) ||
            (privatePeersOnly_ && !net::isPrivatePeerAddress(host))) {
            closesocket(s);
            continue;
        }
        BOOL nodelay = TRUE;
        (void)setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
        DWORD ms = 30000;
        if (setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char*>(&ms), sizeof(ms)) ||
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<char*>(&ms), sizeof(ms))) {
            closesocket(s);
            continue;
        }
        const View address(host);
        const bool loopback = address == "::1" || address.starts_with("127.") ||
                              address.starts_with("::ffff:127.");
        const auto admission = slots_.admit(loopback ? View{} : address);
        if (admission.evict) closeWorker(*admission.evict);
        if (!admission.id) { closesocket(s); continue; }
        workers_.emplace_back(admission.id, s);
        std::thread([this, s, id = admission.id, peer = std::string(host), port = std::atoi(service)]{
            serve(s, id, peer, port);
            std::lock_guard finished(mutex_);
            closesocket(s);
            std::erase_if(workers_, [&](const auto& w) { return w.first == id; });
            slots_.remove(id);
            done_.notify_all();
        }).detach();
    }
    done_.wait(lock, [&]{ return workers_.empty(); });
}

void HttpFront::stop() {
    std::lock_guard lock(mutex_);
    if (listener_ != INVALID_SOCKET) { closesocket(listener_); listener_ = INVALID_SOCKET; }
    for (const auto& worker : workers_) closeWorker(worker.first);
}
// Caller holds `mutex_`. The worker still owns the socket and closes it.
void HttpFront::closeWorker(uint64_t id) {
    for (const auto& [worker, s] : workers_) {
        if (worker != id) continue;
        shutdown(s, SD_BOTH);
        // Winsock can leave a synchronous recv pending after SD_RECEIVE.
        CancelIoEx(reinterpret_cast<HANDLE>(s), nullptr);
    }
}
}  // namespace tv::http

// The host's side of its network processes: starting, watching and restarting
// them, and serving the HTTP requests they pass up. A network process is assumed
// hostile: a message outside the protocol ends it.
#include "HostNetwork.h"
#include "NetLog.h"
#include "NetSandboxInternal.h"
#include "PipeIo.h"
#include "../ProtectedFs.h"
#include "../ServiceIdentity.h"
#include "../WinFs.h"
#include <cstdio>

namespace tv::net {

thread_local Child* currentChild = nullptr;

void PipeWriter::run(HANDLE pipe) {
    for (;;) {
        std::vector<uint8_t> frame;
        {
            std::unique_lock lock(mutex_);
            ready_.wait(lock, [&] { return closed_ || !urgent_.empty() || !bulk_.empty(); });
            if (closed_) return;
            auto& queue = urgent_.empty() ? bulk_ : urgent_;
            (urgent_.empty() ? bulkBytes_ : urgentBytes_) -= queue.front().size();
            frame = std::move(queue.front());
            queue.pop_front();
        }
        if (!writeBytes(pipe, frame.data(), frame.size())) return close();
    }
}

void PipeWriter::close() {
    {
        std::lock_guard lock(mutex_);
        closed_ = true;
        urgent_.clear();
        bulk_.clear();
    }
    ready_.notify_all();
}

bool PipeWriter::push(std::vector<uint8_t> frame, bool urgent, size_t limit) {
    {
        std::lock_guard lock(mutex_);
        size_t& waiting = urgent ? urgentBytes_ : bulkBytes_;
        if (closed_ || waiting + frame.size() > limit) return false;
        waiting += frame.size();
        (urgent ? urgent_ : bulk_).push_back(std::move(frame));
    }
    ready_.notify_one();
    return true;
}

bool PipeWriter::pushVideo(std::vector<uint8_t> frame) {
    {
        std::lock_guard lock(mutex_);
        if (closed_ || (bulkBytes_ && bulkBytes_ + frame.size() > kMaxQueuedVideo)) return false;
        bulkBytes_ += frame.size();
        bulk_.push_back(std::move(frame));
    }
    ready_.notify_one();
    return true;
}

struct Listener {
    uint32_t id = 0;
    std::string address;
    uint16_t port = 0;
    bool privatePeersOnly = false;
    http::Dispatch dispatch;
    bool serving = false, stopping = false, listening = false;
    int active = 0;
};

// What outlives any one child.
struct State {
    std::string name;
    std::wstring exe;
    std::mutex mutex;
    std::condition_variable changed;
    std::map<uint32_t, std::shared_ptr<Listener>> listeners;
    uint32_t nextListener = 1;
    std::shared_ptr<Child> child;
    bool quitting = false;
    std::mutex operations;  // Launching and listening, one at a time.
    int tier = 1;
    uint32_t restarts = 0;
    std::string error;
};

void Child::start() {
    lastFrameMs.store(GetTickCount64());
    const auto self = shared_from_this();
    std::thread([self] { self->control.run(self->process.control); }).detach();
    // Media is one hop further from the wire than it was inside one process, and
    // input from the screen: neither should queue behind ordinary work. The
    // video thread that feeds the first runs at this priority too.
    std::thread([self] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        self->media.run(self->process.media);
    }).detach();
    std::thread([self] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        self->readEvents();
    }).detach();
}

void Child::die(const std::string& why) {
    if (dead.exchange(true)) return;
    DWORD code = STILL_ACTIVE;
    GetExitCodeProcess(process.process, &code);
    process.terminate();
    control.close();
    media.close();
    {
        std::lock_guard lock(replyMutex);
    }
    replied.notify_all();
    {
        std::lock_guard lock(state->mutex);
        if (state->quitting) return;
        state->error = why;
    }
    state->changed.notify_all();
    char exit[24] = "";
    if (code != STILL_ACTIVE) std::snprintf(exit, sizeof(exit), ", exit code 0x%08lX", code);
    netLog(state->name + " network process stopped: it " + why + exit, true);
}

bool Child::send(Msg type, uint32_t id, const std::vector<uint8_t>& payload) {
    if (dead.load()) return false;
    if (control.push(makeFrame(type, id, payload.data(), payload.size()), true, kMaxQueuedControl)) return true;
    die("stopped reading commands");
    return false;
}

bool Child::call(Msg type, uint32_t id, const std::vector<uint8_t>& payload, Msg expect, std::vector<uint8_t>& reply) {
    const uint64_t key = uint64_t(expect) << 32 | id;
    {
        std::lock_guard lock(replyMutex);
        replies.erase(key);
        awaited.insert(key);
    }
    const bool sent = send(type, id, payload);
    std::unique_lock lock(replyMutex);
    if (sent) replied.wait_for(lock, std::chrono::seconds(10), [&] { return dead.load() || replies.count(key); });
    awaited.erase(key);
    if (const auto it = replies.find(key); it != replies.end()) {
        reply = std::move(it->second);
        replies.erase(it);
        return true;
    }
    lock.unlock();
    die("did not answer");
    return false;
}

std::shared_ptr<tailrtc_s> Child::transport(uint32_t id) {
    std::lock_guard lock(rtcMutex);
    const auto it = transports.find(id);
    return it == transports.end() ? nullptr : it->second;
}

void Child::readEvents() {
    FrameHeader header;
    std::vector<uint8_t> payload;
    RateLimit logs(5, 50);
    while (readFrame(process.events, kMaxEventFromNet, header, payload)) {
        lastFrameMs.store(GetTickCount64());
        if (header.type == Msg::Log) {
            const std::string text(payload.begin(), payload.end());
            if (text.size() <= 512 && isPrintable(text, false) && logs.allow(GetTickCount64()))
                netLog(state->name + " process says: " + text);
            continue;
        }
        if (!handle(header, payload)) {
            die("broke the protocol (message " + std::to_string(unsigned(header.type)) + ")");
            break;
        }
    }
    die("closed its event pipe");
    disconnectTransports(*this);
}

bool Child::handle(const FrameHeader& header, const std::vector<uint8_t>& payload) {
    switch (header.type) {
    case Msg::Ping:
        return payload.empty();
    case Msg::Listening:
    case Msg::Created:
    case Msg::Offered: {
        const uint64_t key = uint64_t(header.type) << 32 | header.id;
        {
            std::lock_guard lock(replyMutex);
            if (awaited.count(key)) replies[key] = payload;
        }
        replied.notify_all();
        return true;
    }
    case Msg::ChannelOpen: {
        const size_t index = header.id;
        if (!payload.empty() || index >= kMaxChannels || channelStarted[index]) return false;
        channelStarted[index] = true;
        std::thread([self = shared_from_this(), index] { self->serveChannel(index); }).detach();
        return true;
    }
    default:
        return handleTransportEvent(*this, header, payload);
    }
}

namespace {

// One request, spoken over a channel's pipe pair.
class PipeExchange final : public http::Exchange {
public:
    PipeExchange(Child& child, size_t channel)
        : child_(child), in_(child.process.request[channel]), out_(child.process.response[channel]) {}
    bool broken() const { return broken_; }

    bool admit(const std::string& client) override {
        Writer w;
        w.str(std::string_view(client).substr(0, 256));
        return send(Msg::ResAdmit, w.data()) && expect(Msg::ReqAdmitted, 1) && payload_[0] == 1;
    }
    bool readBody(const http::Sink& sink, bool deadline) override {
        const uint8_t flag = deadline ? 1 : 0;
        if (!send(Msg::ResReadBody, &flag, 1)) return false;
        bool accepted = true;
        while (receive()) {
            if (header_.type == Msg::ReqBodyEnd && payload_.size() == 1) return accepted && payload_[0] == 1;
            // Nothing more may follow a chunk the host refused.
            if (header_.type != Msg::ReqBodyData || !accepted || payload_.empty() || payload_.size() > kBodyChunk) break;
            accepted = sink(reinterpret_cast<const char*>(payload_.data()), payload_.size());
            const uint8_t ack = accepted ? 1 : 0;
            if (!send(Msg::ResBodyAck, &ack, 1)) return false;
        }
        violation();
        return false;
    }
    void serveStatic(const http::Fields& headers, const std::wstring& root) override {
        Writer w;
        writePairs(w, headers);
        w.bytes(root.data(), root.size() * sizeof(wchar_t));
        send(Msg::ResStatic, w.data());
    }
    bool sendHead(const http::ReplyHead& head) override {
        Writer w;
        w.u16(uint16_t(head.status));
        w.boolean(head.close);
        w.u64(head.length);
        writePairs(w, head.headers);
        return send(Msg::ResHead, w.data());
    }
    bool sendData(const char* data, size_t len) override {
        while (len) {
            const size_t part = std::min(len, kBodyChunk);
            if (!send(Msg::ResData, data, part) || !expect(Msg::ReqAck, 1) || payload_[0] != 1) return false;
            data += part;
            len -= part;
        }
        return true;
    }
    void finish(bool ok) override {
        const uint8_t flag = ok ? 1 : 0;
        send(Msg::ResDataEnd, &flag, 1);
    }

private:
    bool send(Msg type, const void* data, size_t len) {
        if (!broken_ && !writeFrame(out_, type, 0, data, len)) broken_ = true;
        return !broken_;
    }
    bool send(Msg type, const std::vector<uint8_t>& payload) { return send(type, payload.data(), payload.size()); }
    bool receive() {
        if (!broken_ && !readFrame(in_, kMaxChannelFromNet, header_, payload_)) broken_ = true;
        return !broken_;
    }
    bool expect(Msg type, size_t size) {
        if (!receive()) return false;
        if (header_.type == type && payload_.size() == size) return true;
        violation();
        return false;
    }
    void violation() {
        if (!broken_) child_.die("broke the request protocol");
        broken_ = true;
    }
    Child& child_;
    const HANDLE in_, out_;
    FrameHeader header_;
    std::vector<uint8_t> payload_;
    bool broken_ = false;
};

}  // namespace

void Child::serveChannel(size_t index) {
    currentChild = this;
    FrameHeader header;
    std::vector<uint8_t> payload;
    while (!dead.load() && readFrame(process.request[index], kMaxChannelFromNet, header, payload)) {
        RequestHead head;
        if (header.type != Msg::ReqBegin || !decodeRequestHead(payload.data(), payload.size(), head)) {
            die("sent an invalid request");
            break;
        }
        std::shared_ptr<Listener> listener;
        {
            std::unique_lock lock(state->mutex);
            if (const auto it = state->listeners.find(header.id); it != state->listeners.end()) listener = it->second;
            if (listener) {
                state->changed.wait(lock, [&] { return listener->serving || listener->stopping || dead.load(); });
                if (listener->stopping || dead.load()) listener.reset();
                else ++listener->active;
            }
        }
        PipeExchange exchange(*this, index);
        if (!listener) {
            // Stopped while the request was on its way.
            http::ReplyHead gone;
            gone.status = 503;
            gone.close = true;
            exchange.sendHead(gone);
            exchange.finish(true);
            continue;
        }
        http::Request request;
        request.method = std::move(head.method);
        request.path = std::move(head.path);
        request.remote_addr = std::move(head.remoteAddr);
        request.remote_port = head.remotePort;
        request.contentLength = head.contentLength;
        for (auto& [k, v] : head.headers) request.headers.try_emplace(std::move(k), std::move(v));
        for (auto& [k, v] : head.params) request.params.try_emplace(std::move(k), std::move(v));
        listener->dispatch(request, exchange);
        {
            std::lock_guard lock(state->mutex);
            --listener->active;
        }
        state->changed.notify_all();
        if (exchange.broken()) break;
    }
    currentChild = nullptr;
}

namespace {

std::shared_ptr<Child> liveChild(State& state) {
    std::lock_guard lock(state.mutex);
    return state.child && !state.child->dead.load() ? state.child : nullptr;
}

// The caller holds `operations`.
std::shared_ptr<Child> ensureChild(const std::shared_ptr<State>& state) {
    if (auto child = liveChild(*state)) return child;
    int first;
    {
        std::lock_guard lock(state->mutex);
        if (state->quitting) return nullptr;
        first = state->tier;
    }
    std::string error;
    if (!fs::isRegularFile(state->exe)) {
        error = "FarviewNet.exe is missing";
    } else if (runningAsSystem() && !fs::isTrustedServiceExecutable(state->exe)) {
        // The service must not run a program that others can replace.
        error = "FarviewNet.exe is not in a protected folder";
    }
    for (int tier = first; error.empty() && tier <= kSandboxTiers; ++tier) {
        auto child = std::make_shared<Child>();
        child->state = state;
        std::string failure;
        if (!launchSandbox(state->exe, tier, child->process, failure)) {
            netLog(state->name + " network process, sandbox tier " + std::to_string(tier) + ": " + failure, true);
            if (tier == kSandboxTiers) error = failure;
            continue;
        }
        const auto& p = child->process;
        netLog(state->name + " network process started: pid " + std::to_string(p.hello.pid) + ", account " + p.account +
                   ", integrity " + std::to_string(p.integrity) + ", sandbox tier " + std::to_string(tier) +
                   (p.hello.win32kLocked ? ", win32k locked" : "") + (p.enforced ? "" : ", NOT ENFORCED (test)"),
               true);
        child->start();
        std::lock_guard lock(state->mutex);
        state->child = child;
        state->tier = tier;
        state->error.clear();
        for (const auto& [id, listener] : state->listeners) listener->listening = false;
        return child;
    }
    netLog(state->name + " network process could not be started; nothing is served over the network from it: " + error,
           true);
    std::lock_guard lock(state->mutex);
    state->tier = 1;
    state->error = error;
    return nullptr;
}

// The caller holds `operations`. Returns the port, or 0.
uint16_t listenOn(State& state, Child& child, Listener& listener) {
    Writer w;
    w.str(listener.address);
    w.u16(listener.port);
    w.boolean(listener.privatePeersOnly);
    std::vector<uint8_t> reply;
    if (!child.call(Msg::Listen, listener.id, w.data(), Msg::Listening, reply)) return 0;
    Reader r(reply);
    const uint16_t port = r.u16();
    const std::string error = r.str(256);
    if (!r.done() || !isPrintable(error, false)) {
        child.die("sent an invalid listen reply");
        return 0;
    }
    std::lock_guard lock(state.mutex);
    if (!port) state.error = error;
    listener.listening = port != 0;
    return port;
}

// Restarts a dead process and puts its listeners back.
void monitor(std::shared_ptr<State> state) {
    ULONGLONG restartAt = 0, startedAt = GetTickCount64(), retryListenAt = 0;
    DWORD backoff = 200;
    std::shared_ptr<Child> watched;
    ULONGLONG lastPass = GetTickCount64();
    for (;;) {
        std::shared_ptr<Child> child;
        bool wanted;
        {
            std::unique_lock lock(state->mutex);
            state->changed.wait_for(lock, std::chrono::milliseconds(250), [&] { return state->quitting; });
            if (state->quitting) return;
            child = state->child;
            wanted = !state->listeners.empty();
        }
        const ULONGLONG now = GetTickCount64();
        // The tick count runs on while the PC sleeps: after a resume every process
        // would look as if it had been silent all that time.
        if (child && now > lastPass + 5000) child->lastFrameMs.store(now);
        lastPass = now;
        if (child != watched) {
            watched = child;
            startedAt = now;
        }
        if (child && !child->dead.load()) {
            if (WaitForSingleObject(child->process.process, 0) == WAIT_OBJECT_0) child->die("exited");
            else if (!child->inCallback.load() && now > child->lastFrameMs.load() + 15000)
                child->die("stopped responding");
        }
        if (child && child->dead.load()) {
            std::lock_guard lock(state->mutex);
            if (state->child == child) {
                state->child.reset();
                ++state->restarts;
                if (now - startedAt > 60000) backoff = 200;
                restartAt = now + backoff;
                backoff = std::min<DWORD>(backoff * 2, 10000);
            }
            continue;
        }
        if (!wanted || (!child && now < restartAt) || (child && now < retryListenAt)) continue;
        std::lock_guard operations(state->operations);
        const auto live = ensureChild(state);
        if (!live) {
            restartAt = now + backoff;
            backoff = std::min<DWORD>(backoff * 2, 10000);
            continue;
        }
        std::vector<std::shared_ptr<Listener>> waiting;
        {
            std::lock_guard lock(state->mutex);
            for (const auto& [id, listener] : state->listeners)
                if (!listener->listening) waiting.push_back(listener);
        }
        for (const auto& listener : waiting)
            if (!listenOn(*state, *live, *listener)) retryListenAt = now + 2000;
    }
}

// One sandbox: the tailnet's or the LAN's. Its last transport takes it down.
struct Sandbox {
    const std::shared_ptr<State> state = std::make_shared<State>();
    std::thread watcher;
    explicit Sandbox(const std::string& name) {
        state->name = name;
        wchar_t path[1024];
        const DWORD n = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
        if (n && n < ARRAYSIZE(path)) state->exe = fs::join(fs::parentPath(path), L"FarviewNet.exe");
        watcher = std::thread(monitor, state);
    }
    ~Sandbox() {
        {
            std::lock_guard lock(state->mutex);
            state->quitting = true;
        }
        state->changed.notify_all();
        watcher.join();
        std::shared_ptr<Child> child;
        {
            std::lock_guard lock(state->mutex);
            child = std::move(state->child);
        }
        if (child) child->die("closing");
    }
};

class SandboxTransport final : public http::Transport {
public:
    explicit SandboxTransport(std::shared_ptr<Sandbox> sandbox) : sandbox_(std::move(sandbox)) {}
    ~SandboxTransport() override { stop(); }

    int listen(const std::string& address, int port, bool privatePeersOnly, http::Dispatch dispatch) override {
        State& state = *sandbox_->state;
        std::lock_guard operations(state.operations);
        auto listener = std::make_shared<Listener>();
        listener->address = address;
        listener->port = uint16_t(port);
        listener->privatePeersOnly = privatePeersOnly;
        listener->dispatch = std::move(dispatch);
        const auto child = ensureChild(sandbox_->state);
        if (!child) {
            std::lock_guard lock(state.mutex);
            error_ = "The sandboxed network process could not be started: " + state.error;
            return -1;
        }
        {
            std::lock_guard lock(state.mutex);
            listener->id = state.nextListener++;
            state.listeners[listener->id] = listener;
        }
        const uint16_t bound = listenOn(state, *child, *listener);
        std::lock_guard lock(state.mutex);
        if (!bound) {
            state.listeners.erase(listener->id);
            error_ = state.error;
            return -1;
        }
        listener->port = bound;  // A restart must come back on the same port.
        listener_ = std::move(listener);
        return bound;
    }
    void serve() override {
        State& state = *sandbox_->state;
        std::unique_lock lock(state.mutex);
        const auto listener = listener_;
        if (!listener) return;
        listener->serving = true;
        state.changed.notify_all();
        state.changed.wait(lock, [&] { return listener->stopping; });
        const auto idle = [&] { return listener->active == 0; };
        if (!state.changed.wait_for(lock, std::chrono::seconds(30), idle)) {
            const auto child = state.child;
            lock.unlock();
            if (child) child->die("held a request while its listener was stopping");
            lock.lock();
            state.changed.wait(lock, idle);
        }
    }
    void stop() override {
        State& state = *sandbox_->state;
        std::shared_ptr<Child> child;
        uint32_t id = 0;
        {
            std::lock_guard lock(state.mutex);
            if (!listener_ || listener_->stopping) return;
            listener_->stopping = true;
            id = listener_->id;
            state.listeners.erase(id);
            child = state.child;
        }
        state.changed.notify_all();
        if (child) child->send(Msg::Unlisten, id);
    }
    std::string error() const override { return error_; }

private:
    const std::shared_ptr<Sandbox> sandbox_;
    std::shared_ptr<Listener> listener_;
    std::string error_;
};

NetProcessInfo describe(State& state) {
    std::lock_guard lock(state.mutex);
    NetProcessInfo info;
    info.name = state.name;
    info.restarts = state.restarts;
    info.error = state.error;
    if (state.child && !state.child->dead.load()) {
        const auto& p = state.child->process;
        info.running = true;
        info.pid = p.hello.pid;
        info.account = p.account;
        info.integrity = p.integrity;
        info.tier = p.tier;
        info.enforced = p.enforced;
    }
    return info;
}

class SandboxNetwork final : public HostNetwork {
public:
    std::shared_ptr<http::Transport> transport(bool lan) override {
        std::lock_guard lock(mutex_);
        std::shared_ptr<Sandbox> sandbox;
        if (lan) {
            sandbox = lan_.lock();
            if (!sandbox) lan_ = sandbox = std::make_shared<Sandbox>("lan");
        } else {
            if (!tailnet_) tailnet_ = std::make_shared<Sandbox>("tailnet");
            sandbox = tailnet_;
        }
        return std::make_shared<SandboxTransport>(std::move(sandbox));
    }
    std::vector<NetProcessInfo> processes() override {
        std::shared_ptr<Sandbox> tailnet, lan;
        {
            std::lock_guard lock(mutex_);
            tailnet = tailnet_;
            lan = lan_.lock();
        }
        std::vector<NetProcessInfo> out;
        if (tailnet) out.push_back(describe(*tailnet->state));
        if (lan) out.push_back(describe(*lan->state));
        return out;
    }

private:
    std::mutex mutex_;
    std::shared_ptr<Sandbox> tailnet_;
    std::weak_ptr<Sandbox> lan_;
};

}  // namespace
}  // namespace tv::net

namespace tv {
std::shared_ptr<HostNetwork> sandboxNetwork() { return std::make_shared<net::SandboxNetwork>(); }
}  // namespace tv

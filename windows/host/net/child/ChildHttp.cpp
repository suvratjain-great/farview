// The network process's HTTP side: HttpFront parses, and each request is put to
// the host over one of the request channels.
#include "../BodyFlow.h"
#include "../HttpFront.h"
#include "Child.h"
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

namespace tv::netchild {
namespace {

struct Channels {
    Pipes pipes;
    // Each used only by the thread that has the channel.
    std::unique_ptr<net::FrameReader> readers[net::kMaxChannels];
    std::mutex mutex;
    std::condition_variable freed;
    std::vector<uint32_t> idle;
    uint32_t opened = 0;

    uint32_t take() {
        std::unique_lock lock(mutex);
        if (idle.empty() && opened < net::kMaxChannels) {
            const uint32_t index = opened++;
            lock.unlock();
            // The host starts a thread for a channel when it is first used.
            sendEvent(net::Msg::ChannelOpen, index);
            return index;
        }
        freed.wait(lock, [&] { return !idle.empty(); });
        const uint32_t index = idle.back();
        idle.pop_back();
        return index;
    }
    void give(uint32_t index) {
        {
            std::lock_guard lock(mutex);
            idle.push_back(index);
        }
        freed.notify_one();
    }
};
Channels channels;

// A broken request pipe means the host is gone, or no longer trusts this process.
[[noreturn]] void hostGone() { ExitProcess(2); }

void send(uint32_t channel, net::Msg type, uint32_t id, const void* data = nullptr, size_t len = 0) {
    if (!net::writeFrame(channels.pipes.request[channel], type, id, data, len)) hostGone();
}

void relay(uint32_t listener, http::Request& req, http::Exchange& exchange) {
    const uint32_t channel = channels.take();
    {
        net::Writer head;
        head.str(req.method);
        head.str(req.path);
        head.str(req.remote_addr);
        head.u16(uint16_t(req.remote_port));
        head.u64(req.contentLength);
        net::writePairs(head, req.headers);
        net::writePairs(head, req.params);
        send(channel, net::Msg::ReqBegin, listener, head.data().data(), head.data().size());
    }
    net::FrameHeader frame;
    std::vector<uint8_t> payload;
    auto& reader = channels.readers[channel];
    if (!reader) reader = std::make_unique<net::FrameReader>(channels.pipes.response[channel], 4096);
    auto receive = [&] {
        if (!reader->read(net::kMaxFromHost, frame, payload)) hostGone();
    };
    auto pairs = [](net::Reader& r, http::Fields& out) {
        const uint32_t count = r.u32();
        for (uint32_t i = 0; i < count && r.ok(); ++i) {
            std::string key = r.str(net::kMaxFromHost), value = r.str(net::kMaxFromHost);
            out[std::move(key)] = std::move(value);
        }
    };
    for (;;) {
        receive();
        net::Reader r(payload);
        switch (frame.type) {
        case net::Msg::ResAdmit: {
            const uint8_t ok = exchange.admit(r.str(256)) ? 1 : 0;
            send(channel, net::Msg::ReqAdmitted, listener, &ok, 1);
            break;
        }
        case net::Msg::ResReadBody: {
            const bool deadline = r.boolean();
            net::SendWindow window(net::kRequestWindow);
            auto ack = [&] {
                receive();
                if (frame.type != net::Msg::ResBodyAck || payload.size() != 1) hostGone();
                return payload[0] ? net::Ack::Accepted : net::Ack::Refused;
            };
            const bool whole = exchange.readBody(
                [&](const char* p, size_t n) {
                    while (n) {
                        const size_t part = std::min(n, net::kBodyChunk);
                        if (!window.open(ack)) return false;
                        send(channel, net::Msg::ReqBodyData, listener, p, part);
                        p += part;
                        n -= part;
                    }
                    return true;
                },
                deadline);
            const bool accepted = window.drain(ack);
            const uint8_t ok = whole && accepted ? 1 : 0;
            send(channel, net::Msg::ReqBodyEnd, listener, &ok, 1);
            break;
        }
        case net::Msg::ResStatic: {
            http::Fields headers;
            pairs(r, headers);
            const std::string root = r.str(net::kMaxFromHost);
            std::wstring wide(root.size() / sizeof(wchar_t), L'\0');
            if (!wide.empty()) std::memcpy(wide.data(), root.data(), wide.size() * sizeof(wchar_t));
            exchange.serveStatic(headers, wide);
            channels.give(channel);
            return;
        }
        case net::Msg::ResHead: {
            http::ReplyHead head;
            head.status = r.u16();
            head.close = r.boolean();
            head.length = r.u64();
            pairs(r, head.headers);
            if (!r.done()) hostGone();
            exchange.sendHead(head);
            break;
        }
        case net::Msg::ResData: {
            const uint8_t ok = exchange.sendData(reinterpret_cast<const char*>(payload.data()), payload.size()) ? 1 : 0;
            send(channel, net::Msg::ReqAck, listener, &ok, 1);
            break;
        }
        case net::Msg::ResDataEnd:
            exchange.finish(r.boolean());
            channels.give(channel);
            return;
        default:
            hostGone();
        }
    }
}

std::mutex listenersMutex;
std::map<uint32_t, std::shared_ptr<http::HttpFront>> listeners;

}  // namespace

void httpInit(const Pipes& pipes) { channels.pipes = pipes; }

void httpListen(uint32_t listener, net::Reader& r) {
    const std::string address = r.str(64);
    const uint16_t port = r.u16();
    const bool privatePeersOnly = r.boolean();
    int bound = -1;
    std::shared_ptr<http::HttpFront> front;
    if (r.done()) {
        front = std::make_shared<http::HttpFront>(
            [listener](http::Request& req, http::Exchange& exchange) { relay(listener, req, exchange); },
            privatePeersOnly);
        bound = front->bind(address.c_str(), port);
    }
    const int error = bound > 0 ? 0 : WSAGetLastError();
    net::Writer reply;
    reply.u16(bound > 0 ? uint16_t(bound) : 0);
    reply.str(bound > 0 ? std::string() : "bind " + address + ":" + std::to_string(port) + " failed, error " +
                                              std::to_string(error));
    if (bound > 0) {
        std::lock_guard lock(listenersMutex);
        listeners[listener] = front;
    }
    // Reply first: a channel request must not overtake it.
    sendEvent(net::Msg::Listening, listener, reply.data());
    if (bound > 0) std::thread([front] { front->run(); }).detach();
}

void httpUnlisten(uint32_t listener) {
    std::shared_ptr<http::HttpFront> front;
    {
        std::lock_guard lock(listenersMutex);
        const auto it = listeners.find(listener);
        if (it == listeners.end()) return;
        front = it->second;
        listeners.erase(it);
    }
    front->stop();
}

}  // namespace tv::netchild

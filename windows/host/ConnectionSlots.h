#pragma once
// Which HTTP connections may hold a worker, and which one gives way when they
// run out. No Windows headers: unit-tested on any platform. Not thread safe.
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tv::http {

// A connection is Idle (waiting for, or sending, a request), Unverified
// (running a request nobody has authenticated) or Authorized. Behind
// tailscale serve every client arrives from loopback, so per-address caps
// cannot protect the owner there. Instead, when the table is full the oldest
// connection in the lowest state is closed to admit the newcomer. Authorized
// requests are never closed, so long transfers are not interrupted; each
// client may only run a bounded number of them at once.
class ConnectionSlots {
public:
    enum class State { Idle = 0, Unverified = 1, Authorized = 2 };
    struct Limits {
        size_t capacity = 64;    // Live connections.
        size_t perSource = 32;   // From one remote address (not loopback).
        size_t perClient = 24;   // Authorized requests running for one client.
        size_t closing = 16;     // Extra entries while closed ones unwind.
    };
    struct Admission {
        uint64_t id = 0;                // 0: refuse the new connection.
        std::optional<uint64_t> evict;  // Connection to shut down.
    };

    ConnectionSlots() = default;
    explicit ConnectionSlots(Limits limits) : limits_(limits) {}

    // `source` is empty for loopback peers, which are not capped by address.
    Admission admit(std::string_view source) {
        Admission out;
        if (entries_.size() >= limits_.capacity + limits_.closing) return out;
        size_t live = 0, fromSource = 0;
        for (const auto& e : entries_) {
            if (e.closing) continue;
            ++live;
            if (!source.empty() && e.source == source) ++fromSource;
        }
        Entry* victim = nullptr;
        const bool sourceFull = !source.empty() && fromSource >= limits_.perSource;
        if (sourceFull || live >= limits_.capacity) {
            for (auto& e : entries_) {
                if (e.closing || e.state == State::Authorized) continue;
                if (sourceFull && e.source != source) continue;
                if (!victim || e.state < victim->state || (e.state == victim->state && e.since < victim->since))
                    victim = &e;
            }
            if (!victim) return out;
            victim->closing = true;
            out.evict = victim->id;
        }
        out.id = ++sequence_;
        entries_.push_back({out.id, out.id, State::Idle, false, std::string(source), {}});
        return out;
    }

    void running(uint64_t id) { move(id, State::Unverified); }
    void idle(uint64_t id) {
        move(id, State::Idle);
        if (auto* e = find(id)) e->client.clear();
    }

    // False if `client` already has its share of authorized requests running.
    // An empty client (the local tray and panel) is not capped.
    bool authorize(uint64_t id, std::string_view client) {
        auto* self = find(id);
        if (!self) return false;
        if (!client.empty()) {
            size_t busy = 0;
            for (const auto& e : entries_)
                if (e.id != id && !e.closing && e.state == State::Authorized && e.client == client) ++busy;
            if (busy >= limits_.perClient) return false;
        }
        move(id, State::Authorized);
        self->client = client;
        return true;
    }

    void remove(uint64_t id) {
        std::erase_if(entries_, [&](const Entry& e) { return e.id == id; });
    }

    size_t size() const { return entries_.size(); }

private:
    struct Entry {
        uint64_t id, since;
        State state;
        bool closing;
        std::string source, client;
    };
    Entry* find(uint64_t id) {
        for (auto& e : entries_)
            if (e.id == id) return &e;
        return nullptr;
    }
    void move(uint64_t id, State state) {
        if (auto* e = find(id); e && e->state != state) {
            e->state = state;
            e->since = ++sequence_;
        }
    }
    Limits limits_;
    uint64_t sequence_ = 0;
    std::vector<Entry> entries_;
};

}  // namespace tv::http

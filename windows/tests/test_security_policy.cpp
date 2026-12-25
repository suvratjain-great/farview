// Pure security policy of the Windows host. Header-only, so it also runs on
// Linux:  g++ -std=c++20 -Wall -Wextra -I windows/host windows/tests/test_security_policy.cpp
#include "AuthRateLimiter.h"
#include "ConnectionSlots.h"
#include "DirectToken.h"
#include "HostArgs.h"
#include "NetPolicy.h"
#include <cstdio>
#include <cstdlib>
#include <string>

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

using namespace tv;

static void testAddresses() {
    for (const char* ok : {"127.0.0.1", "10.0.0.1", "10.255.255.255", "172.16.0.1", "172.31.255.254", "192.168.1.20",
                           "169.254.9.9", "100.64.0.1", "100.127.255.254", "::1", "fd7a:115c:a1e0::1", "fc00::1",
                           "fe80::1", "fe80::1%12", "::ffff:192.168.0.2", "::FFFF:10.1.2.3"})
        CHECK(net::isPrivatePeerAddress(ok));
    for (const char* bad : {"", "8.8.8.8", "1.1.1.1", "172.15.255.255", "172.32.0.1", "192.169.0.1", "100.63.255.255",
                            "100.128.0.1", "169.253.0.1", "11.0.0.1", "0.0.0.0", "198.18.0.1", "255.255.255.255",
                            "192.168.1.1.1", "192.168.1", "192.168.1.256", " 192.168.1.1", "192.168.1.1 ",
                            "2001:db8::1", "2606:4700::1111", "::", "fc::1", "fe8::1", "fec0::1", "::ffff:8.8.8.8",
                            "::192.168.1.1", "localhost", "unknown"})
        CHECK(!net::isPrivatePeerAddress(bad));

    const char* ts = net::kTailscaleRanges;
    CHECK(net::firewallAddressesMatch("100.64.0.0/10,fd7a:115c:a1e0::/48", ts));
    // Windows rewrites IPv4 prefixes as masks and may reorder entries.
    CHECK(net::firewallAddressesMatch("100.64.0.0/255.192.0.0,fd7a:115c:a1e0::/48", ts));
    CHECK(net::firewallAddressesMatch("FD7A:115C:A1E0::/48, 100.64.0.0/255.192.0.0", ts));
    CHECK(net::firewallAddressesMatch("LocalSubnet", "LocalSubnet"));
    for (const char* broader : {"*", "", "100.64.0.0/10", "100.0.0.0/255.0.0.0,fd7a:115c:a1e0::/48",
                                "100.64.0.0/255.192.0.0,fd7a:115c:a1e0::/48,LocalSubnet",
                                "100.64.0.0/255.192.0.0,fd00::/8", "100.64.0.0/255.0.255.0,fd7a:115c:a1e0::/48"})
        CHECK(!net::firewallAddressesMatch(broader, ts));
    CHECK(!net::firewallAddressesMatch("*", "LocalSubnet"));
}

static void testToken() {
    uint8_t random[kDirectTokenLen]{};
    for (size_t i = 0; i < kDirectTokenLen; ++i) random[i] = uint8_t(i * 41 + 7);
    const std::string token = encodeDirectToken(random);
    static_assert(kDirectTokenLen * 5 >= 128, "tokens need at least 128 bits");
    CHECK(token.size() == kDirectTokenLen);
    CHECK(isGeneratedDirectToken(token));
    CHECK(isAcceptableDirectToken(token));
    CHECK(isAcceptableDirectToken("0123456789abcdef0123456789abcdef"));
    CHECK(!isAcceptableDirectToken("A3K9M7"));
    CHECK(!isAcceptableDirectToken("0123456789abcdef"));
    CHECK(!isAcceptableDirectToken("0123456789abcdef0123456789abcde&"));
    CHECK(!isAcceptableDirectToken(""));

    CHECK(directTokenMatches(token, token));
    std::string typed;
    for (size_t i = 0; i < token.size(); ++i) {
        if (i && i % 4 == 0) typed += '-';
        typed += char(token[i] >= 'A' && token[i] <= 'Z' ? token[i] + 32 : token[i]);
    }
    CHECK(directTokenMatches(typed, token));
    CHECK(!directTokenMatches(token.substr(1), token));
    CHECK(!directTokenMatches("", token));
    CHECK(!directTokenMatches("", ""));

    CHECK(directShareURL("192.168.1.5", 7444, token) == "http://192.168.1.5:7444/t/" + token);
    CHECK(directQRURL("192.168.1.5", 7444, token) == "HTTP://192.168.1.5:7444/T/" + token);
    CHECK(directShareURL("10.0.0.2", 7444, "abcdefghijklmnopqrstuvwxyz012345") ==
          "http://10.0.0.2:7444/?token=abcdefghijklmnopqrstuvwxyz012345");
}

static void testRateLimit() {
    using Clock = AuthRateLimiter::Clock;
    const auto t0 = Clock::time_point{} + std::chrono::hours(1);
    const auto after = [&](int seconds) { return t0 + std::chrono::seconds(seconds); };

    {
        AuthRateLimiter limiter;
        for (int i = 0; i < 5; ++i) {
            CHECK(limiter.retryAfter("192.168.1.9", after(i)) == 0);
            limiter.recordFailure("192.168.1.9", after(i));
        }
        CHECK(limiter.retryAfter("192.168.1.9", after(10)) == 50);
        CHECK(limiter.retryAfter("192.168.1.10", after(10)) == 0);
        CHECK(limiter.retryAfter("192.168.1.9", after(61)) == 0);
    }
    {
        // Rotating source addresses: the global limit still applies, and no
        // amount of churn frees an already limited peer.
        AuthRateLimiter limiter;
        limiter.recordSuccess("192.168.1.2");  // The owner's phone.
        for (int i = 0; i < 5; ++i) limiter.recordFailure("192.168.1.66", t0);
        int accepted = 0;
        for (int i = 0; i < 5000; ++i) {
            const std::string peer = "10.0." + std::to_string(i / 250) + "." + std::to_string(i % 250);
            if (limiter.retryAfter(peer, after(1)) == 0) {
                limiter.recordFailure(peer, after(1));
                ++accepted;
            }
        }
        CHECK(accepted == int(AuthRateLimiter::kGlobalLimit) - 5);
        CHECK(limiter.recorded() == AuthRateLimiter::kGlobalLimit);
        CHECK(limiter.retryAfter("192.168.1.66", after(2)) > 0);
        CHECK(limiter.retryAfter("192.168.1.3", after(2)) > 0);
        CHECK(limiter.retryAfter("192.168.1.2", after(2)) == 0);  // Trusted.
        // The trusted device is still held to the per-peer limit.
        for (int i = 0; i < 5; ++i) limiter.recordFailure("192.168.1.2", after(2));
        CHECK(limiter.retryAfter("192.168.1.2", after(3)) > 0);
        CHECK(limiter.retryAfter("192.168.1.3", after(63)) == 0);
        limiter.clear();
        CHECK(!limiter.isTrusted("192.168.1.2"));
    }
    {
        AuthRateLimiter limiter;
        for (int i = 0; i < 40; ++i) limiter.trust("10.1.0." + std::to_string(i));
        CHECK(!limiter.isTrusted("10.1.0.0"));
        CHECK(limiter.isTrusted("10.1.0.39"));
        for (int i = 0; i < 1000; ++i) limiter.recordFailure("10.1.0.39", t0);
        CHECK(limiter.recorded() == AuthRateLimiter::kMaxRecorded);
    }
}

static void testSlots() {
    using Slots = http::ConnectionSlots;
    Slots::Limits small;
    small.capacity = 4;
    small.perSource = 3;
    small.perClient = 2;
    small.closing = 2;

    {
        // Behind tailscale serve everything is loopback (empty source). Idle
        // and unverified connections give way, oldest and lowest first.
        Slots slots(small);
        const auto a = slots.admit("").id, b = slots.admit("").id, c = slots.admit("").id, d = slots.admit("").id;
        CHECK(a && b && c && d);
        slots.running(a);
        CHECK(slots.authorize(a, "100.64.0.9"));  // A long download.
        slots.running(b);                          // Unverified, older than the idle ones.
        auto next = slots.admit("");
        CHECK(next.id && next.evict == c);
        slots.remove(c);
        next = slots.admit("");
        CHECK(next.id && next.evict == d);
        slots.remove(d);
        CHECK(slots.size() == 4);
    }
    {
        // Authorized work is never closed, and one client cannot take it all.
        Slots slots(small);
        const auto a = slots.admit("").id, b = slots.admit("").id, c = slots.admit("").id, d = slots.admit("").id;
        CHECK(slots.authorize(a, "100.64.0.9"));
        CHECK(slots.authorize(b, "100.64.0.9"));
        CHECK(!slots.authorize(c, "100.64.0.9"));
        CHECK(slots.authorize(c, "100.64.0.10"));
        CHECK(slots.authorize(d, ""));
        const auto refused = slots.admit("");
        CHECK(!refused.id && !refused.evict);
        slots.idle(a);  // Keep-alive: now closable again, and frees its share.
        const auto next = slots.admit("");
        CHECK(next.id && next.evict == a);
    }
    {
        // A single remote address reaches its own cap first.
        Slots slots(small);
        const auto first = slots.admit("192.168.1.66").id;
        CHECK(first);
        CHECK(slots.admit("192.168.1.66").id);
        CHECK(slots.admit("192.168.1.66").id);
        const auto owner = slots.admit("192.168.1.2");
        CHECK(owner.id && !owner.evict);
        const auto again = slots.admit("192.168.1.66");
        CHECK(again.id && again.evict == first);
    }
    {
        // Closed connections that have not unwound yet are bounded too.
        Slots slots(small);
        for (int i = 0; i < 4; ++i) CHECK(slots.admit("").id);
        CHECK(slots.admit("").id);
        CHECK(slots.admit("").id);
        CHECK(!slots.admit("").id);
        CHECK(slots.size() == 6);
    }
    {
        // Real limits: 64 idle strangers never keep the owner out.
        Slots slots;
        for (int i = 0; i < 64; ++i) CHECK(slots.admit("").id);
        for (int i = 0; i < 8; ++i) {
            const auto next = slots.admit("");
            CHECK(next.id && next.evict);
        }
    }
}

static void testHostArgs() {
    const std::wstring nonce(hostargs::kEventNonceHexLen, L'a');
    hostargs::ChildArgs sent;
    sent.stopEvent = std::wstring(hostargs::kStopEventPrefix) + nonce;
    sent.sasEvent = std::wstring(hostargs::kSasEventPrefix) + nonce;

    hostargs::ChildArgs got;
    CHECK(hostargs::parseChildArgs(hostargs::buildChildArgs(sent), got));
    CHECK(got.stopEvent == sent.stopEvent && got.sasEvent == sent.sasEvent);

    // No SAS event when the service could not make one.
    sent.sasEvent.clear();
    CHECK(hostargs::parseChildArgs(hostargs::buildChildArgs(sent), got));
    CHECK(got.stopEvent == sent.stopEvent && got.sasEvent.empty());

    CHECK(hostargs::parseChildArgs(L"--host", got));
    CHECK(got.stopEvent.empty() && got.sasEvent.empty());

    CHECK(!hostargs::parseChildArgs(L"", got));
    CHECK(!hostargs::parseChildArgs(L"--tray", got));
    CHECK(!hostargs::parseChildArgs(L"--hostile", got));
    CHECK(!hostargs::parseChildArgs(L"--host extra", got));
    CHECK(!hostargs::parseChildArgs(L"--host --stop-event", got));
    // The fixed names of older builds, which anyone could create first, are not accepted.
    CHECK(!hostargs::parseChildArgs(L"--host --stop-event Global\\TailRemote.ServiceStop", got));
    CHECK(!hostargs::parseChildArgs(L"--host --sas-event " + sent.stopEvent, got));
    CHECK(!hostargs::isServiceEventName(std::wstring(hostargs::kStopEventPrefix) + std::wstring(64, L'G'),
                                        hostargs::kStopEventPrefix));
}

int main() {
    testHostArgs();
    testAddresses();
    testToken();
    testRateLimit();
    testSlots();
    std::puts("test_security_policy: ok");
    return 0;
}

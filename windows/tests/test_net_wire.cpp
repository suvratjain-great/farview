// The protocol and policy between the privileged host and its sandboxed network
// process. Portable, so it also runs on Linux under sanitizers:
//   g++ -std=c++20 -Wall -Wextra -fsanitize=address,undefined -I windows/host windows/tests/test_net_wire.cpp
#include "net/HostPolicy.h"
#include "net/Wire.h"
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

using namespace tv;

static void testFraming() {
    uint8_t raw[net::kFrameHeader];
    net::encodeHeader(raw, {1234, net::Msg::MediaVideo, 0xA1B2C3D4});
    net::FrameHeader h;
    CHECK(net::decodeHeader(raw, 2000, h));
    CHECK(h.length == 1234 && h.type == net::Msg::MediaVideo && h.id == 0xA1B2C3D4);
    CHECK(!net::decodeHeader(raw, 1233, h));
    raw[6] = 1;
    CHECK(!net::decodeHeader(raw, 2000, h));
}

static void testReader() {
    net::Writer w;
    w.u8(7);
    w.u16(513);
    w.u32(70000);
    w.u64(0x1122334455667788ull);
    w.str("hello");
    w.boolean(true);
    const auto data = w.data();
    net::Reader r(data);
    CHECK(r.u8() == 7 && r.u16() == 513 && r.u32() == 70000 && r.u64() == 0x1122334455667788ull);
    CHECK(r.str(5) == "hello" && r.boolean() && r.done());

    for (size_t cut = 0; cut < data.size(); ++cut) {
        net::Reader t(data.data(), cut);
        t.u8();
        t.u16();
        t.u32();
        t.u64();
        t.str(5);
        t.boolean();
        CHECK(!t.done());
    }
    net::Reader tight(data);
    tight.u8();
    tight.u16();
    tight.u32();
    tight.u64();
    CHECK(tight.str(4).empty() && !tight.ok() && tight.u32() == 0);

    const uint8_t two = 2;
    net::Reader b(&two, 1);
    CHECK(!b.boolean() && !b.ok());
    const uint8_t huge[] = {0xFF, 0xFF, 0xFF, 0xFF};
    net::Reader hv(huge, sizeof(huge));
    CHECK(hv.view(SIZE_MAX).empty() && !hv.ok());
}

static std::vector<uint8_t> head(std::string method, std::string path, std::string remote, net::Pairs headers,
                                 net::Pairs params, uint64_t length = 0) {
    net::Writer w;
    w.str(method);
    w.str(path);
    w.str(remote);
    w.u16(51000);
    w.u64(length);
    net::writePairs(w, headers);
    net::writePairs(w, params);
    return w.take();
}

static bool accepts(const std::vector<uint8_t>& raw) {
    net::RequestHead h;
    return net::decodeRequestHead(raw.data(), raw.size(), h);
}

static void testRequestHead() {
    auto good = head("POST", "/api/offer", "127.0.0.1", {{"host", "a.ts.net:7443"}, {"x-t", "a\tb"}},
                     {{"t", "1"}, {"", ""}}, 9);
    net::RequestHead h;
    CHECK(net::decodeRequestHead(good.data(), good.size(), h));
    CHECK(h.method == "POST" && h.path == "/api/offer" && h.remoteAddr == "127.0.0.1" && h.remotePort == 51000);
    CHECK(h.contentLength == 9 && h.headers.size() == 2 && h.params.size() == 2);
    for (size_t cut = 0; cut < good.size(); ++cut) CHECK(!net::decodeRequestHead(good.data(), cut, h));
    auto trailing = good;
    trailing.push_back(0);
    CHECK(!accepts(trailing));

    CHECK(!accepts(head("", "/", "1.2.3.4", {}, {})));
    CHECK(!accepts(head("GE T", "/", "1.2.3.4", {}, {})));
    CHECK(!accepts(head("GET", "", "1.2.3.4", {}, {})));
    CHECK(!accepts(head("GET", "api", "1.2.3.4", {}, {})));
    CHECK(!accepts(head("GET", std::string("/a\0b", 4), "1.2.3.4", {}, {})));
    CHECK(!accepts(head("GET", "/a\r\nX: y", "1.2.3.4", {}, {})));
    CHECK(!accepts(head("GET", "/", "", {}, {})));
    CHECK(!accepts(head("GET", "/", "1.2.3.4 ", {}, {})));
    CHECK(!accepts(head("GET", "/", "1.2.3.4", {{"Host", "x"}}, {})));
    CHECK(!accepts(head("GET", "/", "1.2.3.4", {{"a b", "x"}}, {})));
    CHECK(!accepts(head("GET", "/", "1.2.3.4", {{"a", "x\r\ny"}}, {})));
    CHECK(!accepts(head("GET", "/", "1.2.3.4", {}, {{"a", std::string("\0", 1)}})));
    CHECK(!accepts(head("GET", "/" + std::string(net::kMaxFieldBytes, 'a'), "1.2.3.4", {}, {})));
    CHECK(!accepts(head("GET", "/", "1.2.3.4", {{"a", std::string(40000, 'x')}}, {{"b", std::string(40000, 'y')}})));
    net::Pairs many(net::kMaxFields + 1, {"a", "b"});
    CHECK(!accepts(head("GET", "/", "1.2.3.4", many, {})));
    many.pop_back();
    CHECK(accepts(head("GET", "/", "1.2.3.4", many, {})));
}

static void testStats() {
    net::RtcStats s;
    s.connected = s.audioEnabled = true;
    s.bytesSent = 1ull << 40;
    s.targetBitrate = 5'000'000;
    s.codec = 1;
    s.h265ProfileId = 2;
    s.profileLevelId = "640c2a";
    s.fmtp = "level-asymmetry-allowed=1";
    net::Writer w;
    w.u32(0);
    w.str("v=0\r\n");
    net::writeStats(w, s);
    net::Offered o;
    CHECK(net::decodeOffered(w.data().data(), w.data().size(), o));
    CHECK(o.result == 0 && o.answer == "v=0\r\n" && o.stats.connected && !o.stats.sctpConnected);
    CHECK(o.stats.bytesSent == 1ull << 40 && o.stats.fmtp == s.fmtp && o.stats.profileLevelId == s.profileLevelId);
    for (size_t cut = 0; cut < w.data().size(); ++cut) CHECK(!net::decodeOffered(w.data().data(), cut, o));

    auto refuses = [](net::RtcStats bad, std::string answer = "") {
        net::Writer x;
        x.u32(0);
        x.str(answer);
        net::writeStats(x, bad);
        net::Offered out;
        return !net::decodeOffered(x.data().data(), x.data().size(), out);
    };
    auto bad = s;
    bad.codec = 2;
    CHECK(refuses(bad));
    bad = s;
    bad.h265ProfileId = -1;
    CHECK(refuses(bad));
    bad = s;
    bad.profileLevelId = std::string(16, 'a');
    CHECK(refuses(bad));
    bad = s;
    bad.fmtp = std::string(128, 'a');
    CHECK(refuses(bad));
    bad = s;
    bad.fmtp = "a\nb";
    CHECK(refuses(bad));
    CHECK(refuses(s, std::string("v=0\0", 4)));
    CHECK(refuses(s, std::string(net::kMaxAnswer + 1, 'a')));
}

static void testHello() {
    net::Writer w;
    w.u32(42);
    w.u32(0x1000);
    w.boolean(false);
    w.boolean(false);
    w.boolean(true);
    w.str("S-1-5-19");
    w.str("");
    net::Hello h;
    CHECK(net::decodeHello(w.data().data(), w.data().size(), h));
    CHECK(h.pid == 42 && h.integrity == 0x1000 && h.win32kLocked && h.account == "S-1-5-19" && h.problem.empty());
    for (size_t cut = 0; cut < w.data().size(); ++cut) CHECK(!net::decodeHello(w.data().data(), cut, h));
}

static void testDataChannel() {
    auto ok = [](std::vector<uint8_t> v) { return net::isPlausibleDataChannelMessage(v.data(), v.size()); };
    auto sized = [&](uint8_t tag, size_t n) {
        std::vector<uint8_t> v(n, 0);
        v[0] = tag;
        return ok(v);
    };
    CHECK(sized(1, 10) && !sized(1, 9) && !sized(1, 11));
    CHECK(sized(2, 11) && sized(3, 11) && !sized(3, 12));
    CHECK(sized(4, 15) && !sized(4, 14));
    CHECK(ok({5, 0, 0, 1, 'A'}) && ok({6, 0, 0, 2, 'F', '1'}));
    CHECK(!ok({5, 0, 0, 0}) && !ok({5, 0, 0, 2, 'A'}) && !ok({5, 0, 0}));
    CHECK(ok({7, 1, 0, 'x'}) && !ok({7, 2, 0, 'x'}) && !ok({7, 0, 0}) && !ok({7, 1}));
    CHECK(sized(8, 11) && !sized(8, 10));
    for (const std::string s : {"sas", "request-keyframe", "video-ready"})
        CHECK(ok(std::vector<uint8_t>(s.begin(), s.end())));
    CHECK(!ok({0}) && !ok({9, 1}) && !ok({31}) && !sized('a', 4097));
    CHECK(!net::isPlausibleDataChannelMessage(nullptr, 0));
}

static void testRate() {
    net::RateLimit r(10, 3);
    CHECK(r.allow(1000) && r.allow(1000) && r.allow(1000) && !r.allow(1000));
    CHECK(!r.allow(1050));
    CHECK(r.allow(1150) && !r.allow(1150));
    CHECK(!r.allow(100));  // A clock that goes back adds nothing.
    CHECK(r.allow(100000) && r.allow(100000) && r.allow(100000) && !r.allow(100000));
    CHECK(!r.allow(200000, 4));
}

static void testPolicy() {
    using policy::localKeyMayUse;
    using policy::thisMachineMayUse;
    // Nothing that reaches the screen, keyboard, pointer, clipboard or files.
    for (const char* path : {"/api/offer", "/api/session/abc", "/api/session/abc/input", "/api/clipboard",
                             "/api/drop-target", "/api/files", "/api/files/upload", "/api/files/download",
                             "/api/control-state/x", "/api/displays/1/x", "/api/statusx", "/api/"}) {
        for (const char* method : {"GET", "HEAD", "POST", "PUT", "DELETE", "PATCH", "OPTIONS"}) {
            const bool displayDelete = std::string_view(path) == "/api/displays/1/x";
            CHECK(!localKeyMayUse(method, path) || displayDelete);
            CHECK(!thisMachineMayUse(method, path));
        }
    }
    CHECK(localKeyMayUse("GET", "/") && localKeyMayUse("GET", "/app.js") && !localKeyMayUse("POST", "/app.js"));
    CHECK(localKeyMayUse("GET", "/api/status") && localKeyMayUse("GET", "/api/device") &&
          localKeyMayUse("GET", "/api/peers") && localKeyMayUse("GET", "/api/control-state") &&
          localKeyMayUse("GET", "/api/displays") && localKeyMayUse("GET", "/api/displays/2"));
    CHECK(localKeyMayUse("POST", "/api/settings") && localKeyMayUse("POST", "/api/direct") &&
          localKeyMayUse("POST", "/api/wake") && localKeyMayUse("POST", "/api/displays"));
    CHECK(localKeyMayUse("DELETE", "/api/displays/virtual") && !localKeyMayUse("DELETE", "/api/status"));
    CHECK(!localKeyMayUse("POST", "/api/control-state") && !localKeyMayUse("DELETE", "/api/session/x"));

    CHECK(thisMachineMayUse("GET", "/") && thisMachineMayUse("GET", "/api/status") &&
          thisMachineMayUse("POST", "/api/wake") && thisMachineMayUse("GET", "/api/control-state"));
    CHECK(!thisMachineMayUse("POST", "/api/settings") && !thisMachineMayUse("POST", "/api/direct") &&
          !thisMachineMayUse("POST", "/api/displays") && !thisMachineMayUse("DELETE", "/api/displays/virtual") &&
          !thisMachineMayUse("POST", "/api/control-state") && !thisMachineMayUse("POST", "/app.js"));
}

static void testTokenBody() {
    std::string token;
    CHECK(policy::readTokenBody(R"({"token":"ABC-123"})", token) && token == "ABC-123");
    CHECK(policy::readTokenBody(" {\r\n \"token\" :\t\"x y\" } \n", token) && token == "x y");
    CHECK(policy::readTokenBody(R"({"token":""})", token) && token.empty());
    for (const char* bad : {"", "{", "{}", "[]", R"({"token":1})", R"({"token":"a","x":1})", R"({"token":"a"}x)",
                            R"({"token":"a\"b"})", R"({"token":"a\u0041"})", R"({"Token":"a"})", "{\"token\":\"a\x01\"}"})
        CHECK(!policy::readTokenBody(bad, token));
    CHECK(!policy::readTokenBody("{\"token\":\"" + std::string(600, 'a') + "\"}", token));
    CHECK(!policy::readTokenBody(std::string(2000, ' '), token));
}

static void testToken() {
    policy::TokenFacts good;
    good.queried = true;
    good.userSid = "S-1-5-19";
    good.integrity = 0x1000;
    good.privileges = {"SeChangeNotifyPrivilege"};
    CHECK(policy::tokenProblem(good, true).empty());
    CHECK(policy::tokenProblem(good, false).empty());
    auto t = good;
    t.integrity = 0;
    CHECK(policy::tokenProblem(t, true).empty());
    t = good;
    t.queried = false;
    CHECK(!policy::tokenProblem(t, true).empty());
    t = good;
    t.userSid = "S-1-5-18";
    CHECK(!policy::tokenProblem(t, false).empty());
    t = good;
    t.systemSidEnabled = true;
    CHECK(!policy::tokenProblem(t, false).empty());
    t = good;
    t.userSid = "S-1-5-21-1-2-3-1001";
    CHECK(!policy::tokenProblem(t, true).empty() && policy::tokenProblem(t, false).empty());
    t = good;
    t.adminsEnabled = true;
    CHECK(!policy::tokenProblem(t, false).empty());
    t = good;
    t.privileges.push_back("SeImpersonatePrivilege");
    CHECK(!policy::tokenProblem(t, true).empty());
    t = good;
    t.integrity = 0x2000;
    CHECK(!policy::tokenProblem(t, true).empty());
    CHECK(!policy::tokenProblem(policy::TokenFacts{}, false).empty());
}

// Random bytes and mutated valid messages through every decoder.
static void testGarbage() {
    std::mt19937 rng(1);
    const auto base = head("GET", "/a", "::1", {{"host", "x"}}, {{"q", "1"}});
    for (int i = 0; i < 100000; ++i) {
        std::vector<uint8_t> v = base;
        if (i % 2) v.resize(rng() % 96);
        for (int k = 0, n = 1 + int(rng() % 6); k < n && !v.empty(); ++k) v[rng() % v.size()] = uint8_t(rng());
        net::RequestHead h;
        net::decodeRequestHead(v.data(), v.size(), h);
        net::Offered o;
        net::decodeOffered(v.data(), v.size(), o);
        net::Hello hello;
        net::decodeHello(v.data(), v.size(), hello);
        net::isPlausibleDataChannelMessage(v.data(), v.size());
    }
}

int main() {
    testFraming();
    testReader();
    testRequestHead();
    testStats();
    testHello();
    testDataChannel();
    testRate();
    testPolicy();
    testTokenBody();
    testToken();
    testGarbage();
    std::puts("net wire and host policy tests passed");
}

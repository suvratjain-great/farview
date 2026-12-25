// End-to-end check of the two-process media path with a real browser as the peer.
// The host side here uses only what the product host uses: a server whose
// listener lives in TailRemoteNet.exe, and the tailrtc API carried to it over
// the pipes. The page it serves makes the offer, decodes the video, counts
// audio and data channel traffic and reports back.
//
//   rtc-proxy-host.exe <video.h264> <host address for ICE> [seconds]
//
// <video.h264> is an Annex B stream with access unit delimiters that starts with
// a keyframe. Prints the page's address, then events, then PASS or FAIL.
#include "TailHTTP.h"
#include "net/HostNetwork.h"
#include "tailrtc.h"
#include <windows.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr const char* kPage = R"HTML(<!doctype html><meta charset=utf-8><title>rtc proxy check</title>
<video id=v autoplay muted playsinline></video><pre id=log>starting</pre>
<script>
(async () => {
  const log = t => { document.getElementById('log').textContent += '\n' + t; };
  const seconds = Number(new URLSearchParams(location.search).get('seconds') || 8);
  const pc = new RTCPeerConnection();
  const got = { text: 0, binary: 0, echo: 0 };
  const dc = pc.createDataChannel('control', { ordered: true });
  dc.binaryType = 'arraybuffer';
  dc.onmessage = e => {
    if (typeof e.data === 'string') { if (e.data.startsWith('echo:')) got.echo++; else got.text++; }
    else got.binary += e.data.byteLength;
  };
  let n = 0;
  dc.onopen = () => setInterval(() => dc.send('ping-' + (n++)), 100);
  pc.addTransceiver('video', { direction: 'recvonly' });
  pc.addTransceiver('audio', { direction: 'recvonly' });
  pc.ontrack = e => { if (e.track.kind === 'video') document.getElementById('v').srcObject = new MediaStream([e.track]); };
  await pc.setLocalDescription(await pc.createOffer());
  await new Promise(done => { if (pc.iceGatheringState === 'complete') done();
    pc.onicegatheringstatechange = () => pc.iceGatheringState === 'complete' && done(); setTimeout(done, 2000); });
  const reply = await fetch('/offer', { method: 'POST', body: pc.localDescription.sdp });
  if (!reply.ok) throw new Error('offer refused: ' + await reply.text());
  await pc.setRemoteDescription({ type: 'answer', sdp: await reply.text() });
  log('answer applied');
  await new Promise(done => setTimeout(done, seconds * 1000));
  const result = { state: pc.connectionState, framesDecoded: 0, keyFrames: 0, width: 0, audioPackets: 0,
                   dcText: got.text, dcEcho: got.echo, dcBinary: got.binary };
  for (const s of (await pc.getStats()).values()) {
    if (s.type !== 'inbound-rtp') continue;
    if (s.kind === 'video') { result.framesDecoded = s.framesDecoded || 0; result.keyFrames = s.keyFramesDecoded || 0;
                              result.width = s.frameWidth || 0; }
    if (s.kind === 'audio') result.audioPackets = s.packetsReceived || 0;
  }
  const ok = result.state === 'connected' && result.framesDecoded > seconds * 10 && result.audioPackets > seconds * 10 &&
             result.dcText > seconds * 3 && result.dcEcho > seconds * 3 && result.dcBinary > 0;
  await fetch('/report', { method: 'POST', body: (ok ? 'PASS ' : 'FAIL ') + JSON.stringify(result) });
  log(ok ? 'PASS' : 'FAIL');
})().catch(e => fetch('/report', { method: 'POST', body: 'FAIL ' + e }));
</script>
)HTML";

std::mutex output;
void say(const std::string& line) {
    std::lock_guard lock(output);
    std::cout << line << std::endl;
}

struct Peer {
    tailrtc_t* rtc = nullptr;
    std::atomic<bool> connected{false}, channel{false}, keyframe{true}, gone{false};
    std::atomic<uint32_t> bitrate{0};
    std::atomic<unsigned> messages{0};
};
Peer peer;

// Access units of an Annex B stream, split at the access unit delimiters.
std::vector<std::vector<uint8_t>> accessUnits(const char* path) {
    std::ifstream in(path, std::ios::binary);
    const std::vector<uint8_t> all{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    std::vector<std::vector<uint8_t>> units;
    size_t begin = 0;
    for (size_t i = 0; i + 5 <= all.size(); ++i) {
        if (all[i] || all[i + 1] || all[i + 2] || all[i + 3] != 1 || (all[i + 4] & 0x1F) != 9) continue;
        if (i > begin) units.emplace_back(all.begin() + begin, all.begin() + i);
        begin = i;
    }
    if (all.size() > begin) units.emplace_back(all.begin() + begin, all.end());
    return units;
}

bool isKeyframe(const std::vector<uint8_t>& unit) {
    for (size_t i = 0; i + 4 <= unit.size(); ++i)
        if (!unit[i] && !unit[i + 1] && unit[i + 2] == 1 && (unit[i + 3] & 0x1F) == 5) return true;
    return false;
}

void sendMedia(const std::vector<std::vector<uint8_t>>& units, std::atomic<bool>& stop) {
    size_t next = 0;
    uint32_t video = 0, audio = 0;
    unsigned tick = 0, sent = 0, keyframeRequests = 0, texts = 0;
    int worstMs = 0;
    const uint8_t silence[] = {0xF8, 0xFF, 0xFE};  // 20 ms of Opus silence.
    std::vector<uint8_t> blob(4000, 0x5A);
    auto due = std::chrono::steady_clock::now();
    while (!stop.load()) {
        // 50 ticks a second: audio every tick, video three ticks in five (30 fps).
        due += std::chrono::milliseconds(20);
        std::this_thread::sleep_until(due);
        if (!peer.connected.load() || peer.gone.load()) continue;
        const auto before = std::chrono::steady_clock::now();
        tailrtc_set_media_clock(peer.rtc, static_cast<uint64_t>(before.time_since_epoch().count()));
        tailrtc_send_audio_packet(peer.rtc, silence, sizeof(silence), audio += 960);
        if ((tick % 5) % 2 == 0) {
            if (peer.keyframe.exchange(false)) {
                next = 0;
                ++keyframeRequests;
            }
            const auto& unit = units[next];
            tailrtc_video_frame_t frame{};
            frame.codec = TAILRTC_CODEC_H264;
            frame.data = unit.data();
            frame.len = unit.size();
            frame.rtp_timestamp_90khz = video += 3000;
            frame.is_keyframe = isKeyframe(unit);
            if (tailrtc_send_video_frame_ex(peer.rtc, &frame) >= 0) ++sent;
            next = (next + 1) % units.size();
        }
        if (peer.channel.load() && tick % 5 == 0) {
            const std::string text = "hello-" + std::to_string(texts++);
            tailrtc_send_datachannel(peer.rtc, text.data(), text.size());
            tailrtc_send_datachannel_binary(peer.rtc, blob.data(), blob.size());
        }
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - before);
        worstMs = std::max(worstMs, static_cast<int>(ms.count()));
        if (++tick % 100 == 0) {
            tailrtc_stats_t stats{};
            tailrtc_get_stats(peer.rtc, &stats);
            say("stats: frames queued " + std::to_string(sent) + ", frames sent " + std::to_string(stats.frames_sent) +
                ", packets " + std::to_string(stats.packets_sent) + ", keyframe requests " + std::to_string(keyframeRequests) +
                ", messages received " + std::to_string(peer.messages.load()) + ", target bitrate " +
                std::to_string(peer.bitrate.load()) + ", slowest send tick " + std::to_string(worstMs) + " ms");
        }
    }
}

bool offer(const std::string& sdp, const char* address, std::string& answer) {
    if (peer.rtc) return false;
    tailrtc_config_t config{};
    config.user_data = &peer;
    config.on_connected = [](void* p) {
        static_cast<Peer*>(p)->connected = true;
        say("event: connected");
    };
    config.on_disconnected = [](void* p) {
        static_cast<Peer*>(p)->gone = true;
        say("event: disconnected");
    };
    config.on_request_keyframe = [](void* p) { static_cast<Peer*>(p)->keyframe = true; };
    config.on_target_bitrate = [](void* p, uint32_t bps) { static_cast<Peer*>(p)->bitrate = bps; };
    config.on_datachannel_open = [](void* p, const char* label) {
        static_cast<Peer*>(p)->channel = true;
        say(std::string("event: data channel open: ") + label);
    };
    config.on_datachannel_message = [](void* p, const uint8_t* data, size_t len) {
        auto* self = static_cast<Peer*>(p);
        ++self->messages;
        const std::string echo = "echo:" + std::string(reinterpret_cast<const char*>(data), len);
        tailrtc_send_datachannel(self->rtc, echo.data(), echo.size());
    };
    config.min_bitrate_bps = 300000;
    config.max_bitrate_bps = 8000000;
    config.mtu = 1200;
    peer.rtc = tailrtc_create(&config);
    if (!peer.rtc) {
        say("error: tailrtc_create failed");
        return false;
    }
    tailrtc_set_preferred_codec(peer.rtc, "H264");
    tailrtc_set_bitrate_limits(peer.rtc, 300000, 8000000);
    std::string buffer(32768, '\0');
    const char* addresses[] = {address};
    const int rc = tailrtc_handle_offer(peer.rtc, sdp.c_str(), addresses, 1, buffer.data(), buffer.size());
    if (rc) {
        say("error: tailrtc_handle_offer returned " + std::to_string(rc));
        return false;
    }
    answer = buffer.c_str();
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    const auto units = accessUnits(argv[1]);
    if (units.size() < 2 || !isKeyframe(units[0])) {
        say("FAIL the video file is not an Annex B stream that starts with a keyframe");
        return 2;
    }
    const std::string address = argv[2];
    const int seconds = argc > 3 ? std::atoi(argv[3]) : 8;

    const auto network = tv::sandboxNetwork();
    tv::http::Server server(network->transport(false));
    std::atomic<bool> stop{false};
    std::string report;
    std::mutex reportMutex;
    using tv::http::Response;
    using tv::http::Request;
    server.Get("/", [](const Request&, Response& res) { res.set_content(kPage, "text/html; charset=utf-8"); });
    server.Post("/offer", [&](const Request& req, Response& res) {
        std::string answer;
        if (offer(req.body, address.c_str(), answer)) res.set_content(answer, "application/sdp");
        else res.status = 500;
    });
    server.Post("/report", [&](const Request& req, Response&) {
        std::lock_guard lock(reportMutex);
        report = req.body;
    });
    const int port = server.bind_to_any_port("127.0.0.1");
    if (port <= 0) {
        say("FAIL cannot listen: " + server.bind_error());
        return 1;
    }
    std::thread serving([&] { server.listen_after_bind(); });
    std::thread media(sendMedia, std::cref(units), std::ref(stop));
    say("url http://127.0.0.1:" + std::to_string(port) + "/?seconds=" + std::to_string(seconds));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds + 60);
    std::string result;
    while (result.empty() && std::chrono::steady_clock::now() < deadline) {
        Sleep(100);
        std::lock_guard lock(reportMutex);
        result = report;
    }
    say(result.empty() ? "FAIL no report from the page" : result);
    // A line on standard input ends the run; until then the session stays up so
    // that the caller can check what losing the network process does.
    std::string line;
    std::getline(std::cin, line);
    stop = true;
    media.join();
    if (peer.rtc) tailrtc_destroy(peer.rtc);
    server.stop();
    serving.join();
    return result.starts_with("PASS") ? 0 : 1;
}

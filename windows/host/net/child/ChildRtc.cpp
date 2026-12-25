// The network process's WebRTC side: tailrtc (STUN, DTLS, SRTP, SCTP, SDP),
// driven by the host over the control and media pipes.
#include <winsock2.h>
#include "../Durations.h"
#include "../../media/MediaClock.h"
#include "Child.h"
#include "tailrtc.h"
#include <map>
#include <memory>
#include <mutex>

namespace tv::netchild {
namespace {

struct Session {
    uint32_t id = 0;
    tailrtc_t* rtc = nullptr;
    // Video frames: queued by the host until read here, then packetised.
    net::Durations handoff, packetise;
    ~Session() {
        if (rtc) tailrtc_destroy(rtc);
    }
};

std::mutex sessionsMutex;
std::map<uint32_t, std::shared_ptr<Session>> sessions;

std::shared_ptr<Session> find(uint32_t id) {
    std::lock_guard lock(sessionsMutex);
    const auto it = sessions.find(id);
    return it == sessions.end() ? nullptr : it->second;
}

net::RtcStats statsOf(tailrtc_t* rtc) {
    tailrtc_stats_t st{};
    tailrtc_get_stats(rtc, &st);
    net::RtcStats out;
    out.connected = st.connected != 0;
    out.iceConnected = st.ice_connected != 0;
    out.dtlsConnected = st.dtls_connected != 0;
    out.audioEnabled = st.audio_enabled != 0;
    out.sctpConnected = st.sctp_connected != 0;
    out.datachannelOpen = st.datachannel_open != 0;
    out.packetsSent = st.packets_sent;
    out.bytesSent = st.bytes_sent;
    out.framesSent = st.frames_sent;
    out.pliCount = st.pli_count;
    out.firCount = st.fir_count;
    out.nackCount = st.nack_count;
    out.rtcpRrReceived = st.rtcp_rr_received;
    out.slabDrops = st.slab_drops;
    out.targetBitrate = st.target_bitrate_bps;
    out.codec = st.negotiated_codec == TAILRTC_CODEC_H265 ? 1 : 0;
    out.h265ProfileId = st.negotiated_h265_profile_id >= 0 && st.negotiated_h265_profile_id <= 255
                            ? st.negotiated_h265_profile_id
                            : 0;
    // The offer chose these strings; only printable text crosses to the host.
    auto printable = [](const char* text, size_t max) {
        std::string s(text, strnlen(text, max));
        for (auto& c : s)
            if (c < 32 || c > 126) c = '?';
        return s;
    };
    out.profileLevelId = printable(st.negotiated_profile_level_id, sizeof(st.negotiated_profile_level_id) - 1);
    out.fmtp = printable(st.negotiated_fmtp, sizeof(st.negotiated_fmtp) - 1);
    return out;
}

Session* self(void* ud) { return static_cast<Session*>(ud); }
void onConnected(void* ud) { sendEvent(net::Msg::Connected, self(ud)->id); }
void onDisconnected(void* ud) { sendEvent(net::Msg::Disconnected, self(ud)->id); }
void onKeyframe(void* ud) { sendEvent(net::Msg::Keyframe, self(ud)->id); }
void onBitrate(void* ud, uint32_t bps) {
    net::Writer w;
    w.u32(bps);
    sendEvent(net::Msg::Bitrate, self(ud)->id, w.data());
}
void onChannelOpen(void* ud, const char* label) {
    std::string name = label ? std::string(label, strnlen(label, 64)) : std::string();
    for (auto& c : name)
        if (c < 32 || c > 126) c = '?';
    net::Writer w;
    w.str(name);
    sendEvent(net::Msg::DcOpen, self(ud)->id, w.data());
}
void onMessage(void* ud, const uint8_t* data, size_t len) {
    // Only what the host would accept; anything else would end this process.
    if (net::isPlausibleDataChannelMessage(data, len)) sendEvent(net::Msg::DcMessage, self(ud)->id, data, len);
}

void create(uint32_t id, net::Reader& r) {
    auto session = std::make_shared<Session>();
    session->id = id;
    tailrtc_config_t cfg{};
    cfg.user_data = session.get();
    cfg.on_connected = onConnected;
    cfg.on_disconnected = onDisconnected;
    cfg.on_request_keyframe = onKeyframe;
    cfg.on_target_bitrate = onBitrate;
    cfg.on_datachannel_open = onChannelOpen;
    cfg.on_datachannel_message = onMessage;
    cfg.min_bitrate_bps = r.u32();
    cfg.max_bitrate_bps = r.u32();
    cfg.mtu = r.u16();
    cfg.tailscale_only = r.boolean() ? 1 : 0;
    if (r.done()) session->rtc = tailrtc_create(&cfg);
    const uint8_t ok = session->rtc ? 1 : 0;
    if (ok) {
        std::lock_guard lock(sessionsMutex);
        sessions[id] = session;
    } else {
        logLine("tailrtc_create failed, winsock error " + std::to_string(WSAGetLastError()));
    }
    sendEvent(net::Msg::Created, id, &ok, 1);
}

void offer(uint32_t id, net::Reader& r) {
    const bool renegotiate = r.boolean();
    const std::string sdp = r.str(net::kMaxSdp);
    const uint32_t count = r.u32();
    std::vector<std::string> ips;
    for (uint32_t i = 0; i < count && i < net::kMaxHostIps; ++i) ips.push_back(r.str(128));
    std::vector<const char*> pointers;
    for (const auto& ip : ips) pointers.push_back(ip.c_str());
    const auto session = find(id);
    std::vector<char> answer(net::kMaxAnswer);
    int result = -1;
    if (session && r.done()) {
        result = (renegotiate ? tailrtc_renegotiate_offer : tailrtc_handle_offer)(
            session->rtc, sdp.c_str(), pointers.data(), pointers.size(), answer.data(), answer.size());
    }
    std::string text = result == 0 ? std::string(answer.data(), strnlen(answer.data(), answer.size())) : std::string();
    // An answer echoes parts of the offer: keep it to what the host accepts.
    if (!net::isPrintable(text, true)) {
        result = -1;
        text.clear();
    }
    net::Writer w;
    w.u32(uint32_t(result));
    w.str(text);
    net::writeStats(w, session ? statsOf(session->rtc) : net::RtcStats{});
    sendEvent(net::Msg::Offered, id, w.data());
}

}  // namespace

std::string rtcSelfTest() {
    // Creating one exercises the socket options, key generation and certificate.
    tailrtc_config_t config{};
    tailrtc_t* probe = tailrtc_create(&config);
    if (!probe) return "cannot create a media transport, error " + std::to_string(WSAGetLastError());
    tailrtc_destroy(probe);
    return {};
}

void rtcControl(net::Msg type, uint32_t id, net::Reader& r) {
    if (type == net::Msg::RtcCreate) return create(id, r);
    if (type == net::Msg::RtcOffer) return offer(id, r);
    if (type == net::Msg::RtcDestroy) {
        std::shared_ptr<Session> session;
        {
            std::lock_guard lock(sessionsMutex);
            const auto it = sessions.find(id);
            if (it == sessions.end()) return;
            session = std::move(it->second);
            sessions.erase(it);
        }
        if (session->handoff.count())
            logLine("video session " + std::to_string(id) + ": " + std::to_string(session->handoff.count()) +
                    " frames; host to network process " + session->handoff.summary() + "; packetising " +
                    session->packetise.summary());
        return;  // Destroyed here, outside the lock.
    }
    const auto session = find(id);
    if (!session) return;
    switch (type) {
    case net::Msg::RtcCodec: {
        const std::string codec = r.str(16);
        if (r.done()) tailrtc_set_preferred_codec(session->rtc, codec.c_str());
        break;
    }
    case net::Msg::RtcMain10: {
        const bool on = r.boolean();
        if (r.done()) tailrtc_set_prefer_h265_main10(session->rtc, on);
        break;
    }
    case net::Msg::RtcTailnetOnly: {
        const bool on = r.boolean();
        if (r.done()) tailrtc_set_tailscale_only(session->rtc, on);
        break;
    }
    case net::Msg::RtcLimits: {
        const uint32_t min = r.u32(), max = r.u32();
        if (r.done()) tailrtc_set_bitrate_limits(session->rtc, min, max);
        break;
    }
    case net::Msg::RtcSend: {
        const bool binary = r.boolean();
        const std::string_view data = r.view(net::kMaxDataChannel);
        if (!r.done() || data.empty()) break;
        if (binary)
            tailrtc_send_datachannel_binary(session->rtc, reinterpret_cast<const uint8_t*>(data.data()), data.size());
        else
            tailrtc_send_datachannel(session->rtc, data.data(), data.size());
        break;
    }
    default:
        break;
    }
}

void rtcMedia(net::Msg type, uint32_t id, const std::vector<uint8_t>& payload) {
    const auto session = find(id);
    if (!session) return;
    net::Reader r(payload);
    if (type == net::Msg::MediaClock) {
        const uint64_t ns = r.u64();
        if (r.done()) tailrtc_set_media_clock(session->rtc, ns);
    } else if (type == net::Msg::MediaAudio) {
        const uint32_t timestamp = r.u32();
        if (r.ok() && payload.size() > 4 && payload.size() - 4 <= net::kMaxAudioPayload)
            tailrtc_send_audio_packet(session->rtc, payload.data() + 4, payload.size() - 4, timestamp);
    } else if (type == net::Msg::MediaVideo) {
        // See net::kVideoFrameHead.
        const uint8_t codec = r.u8();
        const bool key = r.boolean();
        r.u16();
        const uint32_t timestamp = r.u32();
        const uint64_t queued = r.u64();
        if (!r.ok() || codec > 1 || payload.size() <= net::kVideoFrameHead) return;
        const uint64_t arrived = mediaNowNs();
        tailrtc_video_frame_t frame{};
        frame.codec = codec ? TAILRTC_CODEC_H265 : TAILRTC_CODEC_H264;
        frame.data = payload.data() + net::kVideoFrameHead;
        frame.len = payload.size() - net::kVideoFrameHead;
        frame.rtp_timestamp_90khz = timestamp;
        frame.is_keyframe = key;
        tailrtc_send_video_frame_ex(session->rtc, &frame);
        session->handoff.add(arrived > queued ? (arrived - queued) / 1000 : 0);
        session->packetise.add((mediaNowNs() - arrived) / 1000);
    }
}

void rtcTick() {
    static unsigned ticks = 0;
    static bool fineTimer = false;
    std::vector<std::shared_ptr<Session>> live;
    {
        std::lock_guard lock(sessionsMutex);
        for (const auto& [id, session] : sessions) live.push_back(session);
    }
    for (const auto& session : live) {
        net::Writer w;
        net::writeStats(w, statsOf(session->rtc));
        sendEvent(net::Msg::Stats, session->id, w.data());
    }
    // The packet pacer needs millisecond sleeps. winmm is not loaded here (it
    // needs user32), so ask the kernel directly.
    if (fineTimer != !live.empty()) {
        using SetResolution = LONG(NTAPI*)(ULONG, BOOLEAN, PULONG);
        const auto set = reinterpret_cast<SetResolution>(
            reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtSetTimerResolution")));
        ULONG actual = 0;
        fineTimer = !live.empty();
        if (set) set(10000, fineTimer ? TRUE : FALSE, &actual);
    }
    if (++ticks % 20 == 0) sendEvent(net::Msg::Ping, 0);
}

}  // namespace tv::netchild

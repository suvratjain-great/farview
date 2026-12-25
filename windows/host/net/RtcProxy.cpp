// The tailrtc C API (tailrtc.h) as the host sees it: every call is a message to
// the network process that made the request, and every callback is an event from
// it, checked before it reaches the session.
#include "NetLog.h"
#include "NetSandboxInternal.h"
#include "PipeIo.h"
#include "../media/MediaClock.h"
#include <cstring>

namespace tv::net {
namespace {

template <class Callback>
void invoke(Child& child, tailrtc_s& t, Callback callback) {
    std::lock_guard lock(t.callbackMutex);
    if (t.closed) return;
    child.inCallback.store(true);
    callback(t.config);
    child.inCallback.store(false);
    child.lastFrameMs.store(GetTickCount64());
}

std::vector<uint8_t> oneByte(bool value) { return {uint8_t(value ? 1 : 0)}; }

// A frame's RTP timestamp is its capture time on the 90 kHz media clock, so its
// age when the encoder delivers it covers capture, colour conversion and encode.
// Refreshes of an unchanged screen are stamped when they are made.
void noteFrameAge(tailrtc_s& t, uint32_t rtp90k) {
    const uint32_t now90k = uint32_t(tv::mediaNowNs() / 1000 * 9 / 100);
    const int32_t age = int32_t(now90k - rtp90k);
    if (age >= 0 && age < 90000 * 10) t.frameAge.add(uint64_t(age) * 100 / 9);
}

int negotiate(tailrtc_t* rtc, bool renegotiate, const char* sdp, const char* const* ips, size_t count, char* answer,
              size_t capacity) {
    if (!rtc || !sdp || !answer || !capacity || (count && !ips)) return -1;
    const size_t length = strnlen(sdp, kMaxSdp + 1);
    if (length > kMaxSdp) return -1;
    Writer w;
    w.boolean(renegotiate);
    w.str({sdp, length});
    count = std::min(count, kMaxHostIps);
    w.u32(uint32_t(count));
    for (size_t i = 0; i < count; ++i) w.str(ips[i]);
    std::vector<uint8_t> reply;
    Offered offered;
    if (!rtc->child->call(Msg::RtcOffer, rtc->id, w.data(), Msg::Offered, reply)) return -1;
    if (!decodeOffered(reply.data(), reply.size(), offered)) {
        rtc->child->die("sent an invalid answer");
        return -1;
    }
    if (offered.result != 0) return offered.result < 0 ? offered.result : -1;
    if (offered.answer.size() >= capacity) return -1;
    std::memcpy(answer, offered.answer.c_str(), offered.answer.size() + 1);
    std::lock_guard lock(rtc->statsMutex);
    rtc->stats = offered.stats;
    return 0;
}

int sendData(tailrtc_t* rtc, const uint8_t* data, size_t len, bool binary) {
    if (!rtc || !data || !len || len > kMaxDataChannel) return -1;
    Writer w;
    w.boolean(binary);
    w.bytes(data, len);
    return rtc->child->send(Msg::RtcSend, rtc->id, w.data()) ? 0 : -1;
}

}  // namespace

bool handleTransportEvent(Child& child, const FrameHeader& header, const std::vector<uint8_t>& payload) {
    // A session the host has already destroyed may still have events in flight.
    const auto t = child.transport(header.id);
    Reader r(payload);
    const uint64_t now = GetTickCount64();
    switch (header.type) {
    case Msg::Connected:
        if (!payload.empty()) return false;
        if (t && !t->connected.exchange(true))
            invoke(child, *t, [](const tailrtc_config_t& c) { if (c.on_connected) c.on_connected(c.user_data); });
        return true;
    case Msg::Disconnected:
        if (!payload.empty()) return false;
        if (t && !t->disconnected.exchange(true))
            invoke(child, *t, [](const tailrtc_config_t& c) { if (c.on_disconnected) c.on_disconnected(c.user_data); });
        return true;
    case Msg::Keyframe:
        if (!payload.empty()) return false;
        if (t && t->keyframes.allow(now))
            invoke(child, *t,
                   [](const tailrtc_config_t& c) { if (c.on_request_keyframe) c.on_request_keyframe(c.user_data); });
        return true;
    case Msg::Bitrate: {
        const uint32_t bps = r.u32();
        if (!r.done()) return false;
        if (t && t->bitrates.allow(now))
            invoke(child, *t,
                   [bps](const tailrtc_config_t& c) { if (c.on_target_bitrate) c.on_target_bitrate(c.user_data, bps); });
        return true;
    }
    case Msg::DcOpen: {
        const std::string label = r.str(64);
        if (!r.done() || !isPrintable(label, false)) return false;
        if (t && t->channelOpens < 8) {
            ++t->channelOpens;
            invoke(child, *t, [&](const tailrtc_config_t& c) {
                if (c.on_datachannel_open) c.on_datachannel_open(c.user_data, label.c_str());
            });
        }
        return true;
    }
    case Msg::DcMessage:
        if (!isPlausibleDataChannelMessage(payload.data(), payload.size())) return false;
        // Input arrives only over an established connection.
        if (t && t->connected.load() && t->channelOpens && t->messages.allow(now) &&
            t->bytes.allow(now, double(payload.size())))
            invoke(child, *t, [&](const tailrtc_config_t& c) {
                if (c.on_datachannel_message) c.on_datachannel_message(c.user_data, payload.data(), payload.size());
            });
        return true;
    case Msg::Stats: {
        RtcStats stats;
        if (!readStats(r, stats) || !r.done()) return false;
        if (t) {
            std::lock_guard lock(t->statsMutex);
            t->stats = std::move(stats);
        }
        return true;
    }
    default:
        return false;
    }
}

void disconnectTransports(Child& child) {
    std::vector<std::shared_ptr<tailrtc_s>> all;
    {
        std::lock_guard lock(child.rtcMutex);
        for (const auto& [id, t] : child.transports) all.push_back(t);
    }
    for (const auto& t : all)
        if (!t->disconnected.exchange(true))
            invoke(child, *t, [](const tailrtc_config_t& c) { if (c.on_disconnected) c.on_disconnected(c.user_data); });
}

}  // namespace tv::net

using namespace tv::net;

tailrtc_t* tailrtc_create(const tailrtc_config_t* config) {
    if (!config || !currentChild || currentChild->dead.load()) return nullptr;
    auto t = std::make_shared<tailrtc_s>();
    t->child = currentChild->shared_from_this();
    t->config = *config;
    Child& child = *t->child;
    {
        std::lock_guard lock(child.rtcMutex);
        if (child.transports.size() >= kMaxTransports) return nullptr;
        t->id = child.nextTransport++;
        child.transports[t->id] = t;
    }
    Writer w;
    w.u32(config->min_bitrate_bps);
    w.u32(config->max_bitrate_bps);
    w.u16(config->mtu);
    w.boolean(config->tailscale_only != 0);
    std::vector<uint8_t> reply;
    if (child.call(Msg::RtcCreate, t->id, w.data(), Msg::Created, reply) && reply == oneByte(true)) return t.get();
    tailrtc_destroy(t.get());
    return nullptr;
}

void tailrtc_destroy(tailrtc_t* rtc) {
    if (!rtc) return;
    if (rtc->frameAge.count())
        tv::netLog("video session " + std::to_string(rtc->id) + ": " + std::to_string(rtc->frameAge.count()) +
               " frames encoded, " + std::to_string(rtc->framesRefused.load()) +
               " not handed over; capture to encoder output " + rtc->frameAge.summary());
    {
        std::lock_guard lock(rtc->callbackMutex);
        rtc->closed = true;
    }
    const auto child = rtc->child;
    child->send(Msg::RtcDestroy, rtc->id);
    std::shared_ptr<tailrtc_s> last;
    std::lock_guard lock(child->rtcMutex);
    if (const auto it = child->transports.find(rtc->id); it != child->transports.end()) {
        last = std::move(it->second);
        child->transports.erase(it);
    }
}

void tailrtc_set_preferred_codec(tailrtc_t* rtc, const char* codec) {
    if (!rtc) return;
    const std::string name = codec ? std::string(codec, strnlen(codec, 16)) : std::string("H264");
    rtc->wantH265.store(name == "H265" || name == "HEVC");
    Writer w;
    w.str(name);
    rtc->child->send(Msg::RtcCodec, rtc->id, w.data());
}

void tailrtc_set_prefer_h265_main10(tailrtc_t* rtc, int enabled) {
    if (rtc) rtc->child->send(Msg::RtcMain10, rtc->id, oneByte(enabled != 0));
}

void tailrtc_set_tailscale_only(tailrtc_t* rtc, int enabled) {
    if (rtc) rtc->child->send(Msg::RtcTailnetOnly, rtc->id, oneByte(enabled != 0));
}

void tailrtc_set_bitrate_limits(tailrtc_t* rtc, uint32_t min_bps, uint32_t max_bps) {
    if (!rtc) return;
    Writer w;
    w.u32(min_bps);
    w.u32(max_bps);
    rtc->child->send(Msg::RtcLimits, rtc->id, w.data());
}

int tailrtc_handle_offer(tailrtc_t* rtc, const char* offer_sdp, const char* const* host_ips, size_t host_ip_count,
                         char* answer_buf, size_t answer_cap) {
    return negotiate(rtc, false, offer_sdp, host_ips, host_ip_count, answer_buf, answer_cap);
}

int tailrtc_renegotiate_offer(tailrtc_t* rtc, const char* offer_sdp, const char* const* host_ips, size_t host_ip_count,
                              char* answer_buf, size_t answer_cap) {
    return negotiate(rtc, true, offer_sdp, host_ips, host_ip_count, answer_buf, answer_cap);
}

int tailrtc_send_datachannel(tailrtc_t* rtc, const char* utf8, size_t len) {
    return sendData(rtc, reinterpret_cast<const uint8_t*>(utf8), len, false);
}

int tailrtc_send_datachannel_binary(tailrtc_t* rtc, const uint8_t* data, size_t len) {
    return sendData(rtc, data, len, true);
}

void tailrtc_set_media_clock(tailrtc_t* rtc, uint64_t host_time_ns) {
    if (!rtc) return;
    Writer w;
    w.u64(host_time_ns);
    rtc->child->media.push(makeFrame(Msg::MediaClock, rtc->id, w.data().data(), w.data().size()), true,
                           kMaxQueuedAudio);
}

int tailrtc_send_audio_packet(tailrtc_t* rtc, const uint8_t* opus_data, size_t len, uint32_t rtp_ts_48khz) {
    if (!rtc || !opus_data || !len || len > kMaxAudioPayload) return -1;
    auto frame = makeFrame(Msg::MediaAudio, rtc->id, nullptr, 0);
    frame.resize(kFrameHeader + 4 + len);
    store32(frame.data(), uint32_t(4 + len));
    store32(frame.data() + kFrameHeader, rtp_ts_48khz);
    std::memcpy(frame.data() + kFrameHeader + 4, opus_data, len);
    return rtc->child->media.push(std::move(frame), true, kMaxQueuedAudio) ? 0 : -1;
}

// Called on the encoder thread. A process that falls behind loses video frames,
// never the encoder's time: everything up to the next key frame is dropped.
int tailrtc_send_video_frame_ex(tailrtc_t* rtc, const tailrtc_video_frame_t* video) {
    if (!rtc || !video || !video->data || !video->len || video->len > kMaxFromHost - kVideoFrameHead || video->is_avcc)
        return -1;
    noteFrameAge(*rtc, video->rtp_timestamp_90khz);
    if (rtc->needKeyframe.load() && !video->is_keyframe) {
        rtc->framesRefused.fetch_add(1);
        return 0;
    }
    auto frame = makeFrame(Msg::MediaVideo, rtc->id, nullptr, 0);
    frame.reserve(kFrameHeader + kVideoFrameHead + video->len);
    frame.resize(kFrameHeader + kVideoFrameHead);
    store32(frame.data(), uint32_t(kVideoFrameHead + video->len));
    frame[kFrameHeader] = video->codec == TAILRTC_CODEC_H265 ? 1 : 0;
    frame[kFrameHeader + 1] = video->is_keyframe ? 1 : 0;
    store32(frame.data() + kFrameHeader + 4, video->rtp_timestamp_90khz);
    // The performance counter is one clock for every process.
    const uint64_t queued = tv::mediaNowNs();
    store32(frame.data() + kFrameHeader + 8, uint32_t(queued));
    store32(frame.data() + kFrameHeader + 12, uint32_t(queued >> 32));
    frame.insert(frame.end(), video->data, video->data + video->len);
    if (rtc->child->media.pushVideo(std::move(frame))) {
        rtc->needKeyframe.store(false);
        return 0;
    }
    rtc->needKeyframe.store(true);
    rtc->framesRefused.fetch_add(1);
    if (rtc->config.on_request_keyframe) rtc->config.on_request_keyframe(rtc->config.user_data);
    return -1;
}

void tailrtc_get_stats(tailrtc_t* rtc, tailrtc_stats_t* out) {
    if (!out) return;
    *out = {};
    if (!rtc || rtc->child->dead.load()) return;
    std::lock_guard lock(rtc->statsMutex);
    const RtcStats& s = rtc->stats;
    out->connected = s.connected;
    out->ice_connected = s.iceConnected;
    out->dtls_connected = s.dtlsConnected;
    out->audio_enabled = s.audioEnabled;
    out->sctp_connected = s.sctpConnected;
    out->datachannel_open = s.datachannelOpen;
    out->packets_sent = s.packetsSent;
    out->bytes_sent = s.bytesSent;
    out->frames_sent = s.framesSent;
    out->pli_count = s.pliCount;
    out->fir_count = s.firCount;
    out->nack_count = s.nackCount;
    out->rtcp_rr_received = s.rtcpRrReceived;
    out->slab_drops = s.slabDrops;
    out->target_bitrate_bps = s.targetBitrate;
    // Only a codec the host asked for.
    const bool h265 = s.codec == 1 && rtc->wantH265.load();
    out->negotiated_codec = h265 ? TAILRTC_CODEC_H265 : TAILRTC_CODEC_H264;
    out->negotiated_h265_profile_id = h265 ? s.h265ProfileId : 0;
    std::memcpy(out->negotiated_profile_level_id, s.profileLevelId.c_str(),
                std::min(s.profileLevelId.size(), sizeof(out->negotiated_profile_level_id) - 1));
    std::memcpy(out->negotiated_fmtp, s.fmtp.c_str(), std::min(s.fmtp.size(), sizeof(out->negotiated_fmtp) - 1));
}

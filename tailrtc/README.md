# TailRTC

**TailRTC** is the small C11 WebRTC host engine that Farview uses to stream a
desktop to standard browsers. It is not a general-purpose WebRTC SDK: it sends
video and audio, carries reliable data channels, and connects point to point over
Tailscale or a LAN. It does not receive media and has no TURN relay.

It was written by Lewis Orton for
[TailRemote](https://github.com/LewisOrton/tailremote), of which Farview is a
modified version ([NOTICE.md](../NOTICE.md)). The library keeps its original name.
Upstream's benchmarks are not repeated here, because they were not measured on
this version.

## Architecture & Module Map

```text
tailrtc/
├── include/tailrtc.h        # Minimal portable C11 ABI (Windows C++ & Linux C11)
├── src/
│   ├── tailrtc.c            # Dual-stack UDP I/O thread, packet demux, pacing, NACK/RTX, renegotiation
│   ├── sdp.c                # Multi-m-section BUNDLE SDP offer parser & answer generator (RFC 8843)
│   ├── ice_stun.c           # Host ICE & STUN Binding (RFC 5389 IPv4/IPv6 XOR-MAPPED-ADDRESS, HMAC)
│   ├── dtls.c               # Mbed TLS 3.6.x DTLS 1.2 + RFC 5764 use_srtp exporter + WANT_WRITE buffer
│   ├── srtp_wrap.c          # Pure C11 RFC 3711 SRTP/SRTCP (AES-128-CTR + HMAC-SHA1 via Mbed TLS)
│   ├── rtp_rtcp.c           # RFC 6184 H.264, RFC 7798 HEVC, RFC 4588 RTX, RFC 8285 playout-delay/TWCC, RTCP SR/NACK/PLI
│   ├── bwe.c                # Pure C11 TWCC feedback parser + Trendline GCC bandwidth estimator
│   ├── sctp.c               # Pure C11 SCTP-over-DTLS (RFC 4960/9260) + DCEP (RFC 8832)
│   └── slab.c               # Pre-allocated 4-byte-aligned 1024-slot lock-free SPSC TX slab ring
└── tests/                   # 8 standalone C11 unit & adversarial tests (ASan + UBSan + Release)
```

## Licence

[AGPL-3.0](../LICENSE). Third-party notices: [THIRD_PARTY_LICENSES.md](../THIRD_PARTY_LICENSES.md).

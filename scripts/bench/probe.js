// Runs inside the viewer page, before the viewer's own scripts. It only watches: it reads
// the counter the benchmark app paints from each presented video frame.
// Used by run.mjs, and by hand on a real machine (see README.md).
(() => {
  if (window.__bench) return;
  const B = (window.__bench = { frames: [], keys: [], clips: [], pcs: [], badFrames: 0 });

  const Native = window.RTCPeerConnection;
  if (Native) {
    window.RTCPeerConnection = class extends Native {
      constructor(...args) {
        super(...args);
        B.pcs.push(this);
      }
      createDataChannel(label, options) {
        const channel = super.createDataChannel(label, options);
        if (label === 'input') {
          channel.addEventListener('message', ({ data }) => {
            if (data instanceof ArrayBuffer) readClipboardOffer(data);
          });
        }
        return channel;
      }
    };
  }

  function readClipboardOffer(data) {
    const v = new DataView(data);
    if (v.byteLength < 3 || v.getUint8(0) !== 0x13) return;
    const text = new TextDecoder();
    let off = 3;
    for (let i = 0; i < v.getUint16(1, true); i++) {
      const size = v.getUint32(off, true) + v.getUint32(off + 4, true) * 4294967296;
      off += 8;
      const tokenLen = v.getUint16(off, true);
      const token = text.decode(new Uint8Array(data, off + 2, tokenLen));
      off += 2 + tokenLen;
      const nameLen = v.getUint16(off, true);
      off += 2 + nameLen;
      B.clips.push({ size, token, t: performance.now() });
    }
  }

  addEventListener('keydown', (e) => {
    if (!e.repeat) B.keys.push(performance.now());
  }, true);

  const canvas = new OffscreenCanvas(40, 1);
  const ctx = canvas.getContext('2d', { willReadFrequently: true });
  function decode(video) {
    const block = video.videoWidth / 40;
    if (!block) return null;
    ctx.imageSmoothingEnabled = false;
    ctx.drawImage(video, 0, 0, video.videoWidth, block, 0, 0, 40, 1);
    const px = ctx.getImageData(0, 0, 40, 1).data;
    const read = (from, bits) => {
      let n = 0;
      for (let i = from; i < from + bits; i++) n = n * 2 + (px[i * 4 + 1] > 127 ? 1 : 0);
      return n;
    };
    const seq = read(0, 16);
    const key = read(16, 16);
    const check = (seq ^ (seq >> 8) ^ key ^ (key >> 8) ^ 0x5a) & 0xff;
    return check === read(32, 8) ? { seq, key } : null;
  }

  function attach() {
    const video = document.getElementById('screen');
    if (!video) {
      requestAnimationFrame(attach);
      return;
    }
    const step = (now, meta) => {
      const code = decode(video);
      if (code) B.frames.push({ t: meta.expectedDisplayTime, seq: code.seq, key: code.key });
      else B.badFrames++;
      video.requestVideoFrameCallback(step);
    };
    video.requestVideoFrameCallback(step);
  }
  if (document.readyState === 'loading') addEventListener('DOMContentLoaded', attach);
  else attach();

  // Milliseconds to add to performance.now() to get wall-clock time.
  B.wallOffset = () => {
    const samples = [];
    for (let i = 0; i < 5; i++) {
      const start = Date.now();
      let now;
      while ((now = Date.now()) === start);
      samples.push(now - performance.now());
    }
    return samples.sort((a, b) => a - b)[2];
  };

  B.stats = async () => {
    const pc = B.pcs[B.pcs.length - 1];
    if (!pc) return null;
    const out = { t: performance.now() };
    // The floor the viewer itself has asked the browser for, if any.
    out.jitterTarget = pc.getReceivers().find((r) => r.track.kind === 'video')?.jitterBufferTarget ?? null;
    for (const r of (await pc.getStats()).values()) {
      if (r.type === 'inbound-rtp' && r.kind === 'audio') {
        out.audioPackets = r.packetsReceived ?? 0;
        out.audioDelay = r.jitterBufferDelay ?? 0;
        out.audioEmitted = r.jitterBufferEmittedCount ?? 0;
        out.audioConcealed = r.concealedSamples ?? 0;
      }
      if (r.type === 'inbound-rtp' && r.kind === 'video') {
        for (const k of ['framesDecoded', 'framesDropped', 'framesReceived', 'freezeCount',
          'totalFreezesDuration', 'bytesReceived', 'packetsLost', 'packetsReceived', 'nackCount',
          'pliCount', 'keyFramesDecoded', 'jitterBufferDelay', 'jitterBufferEmittedCount',
          'totalDecodeTime', 'qpSum', 'retransmittedPacketsReceived']) out[k] = r[k] ?? 0;
        out.codecId = r.codecId;
        out.width = r.frameWidth;
        out.height = r.frameHeight;
      }
    }
    return out;
  };
})();

// Injected by Compare-Farview.ps1 into the viewer page before the web client's
// own scripts. It reads the host's code block out of the decoded video, clicks
// through the client, times each click until the block flips on screen, and
// reads the receiver's statistics. Clicks and frames are timed on this one
// clock, so no clock has to agree with the host's. The layout numbers are those
// of CompareCode.cs and CompareTarget.cs.
(() => {
  if (window.__compare || window !== window.top) return;

  const COLUMNS = 13, ROWS = 6, MAGIC = 0xa5;
  const CODE_LEFT = 0.02, CODE_TOP = 0.04, CELL_WIDTH = 0.033, CELL_HEIGHT = 0.055;
  const PATCH = { left: 0.74, top: 0.28, width: 0.05, height: 0.07 };
  const CLICK = { x: 0.9, y: 0.52 };
  const MISS_MS = 1500, CELL_PX = 12;

  const connections = [];
  const Native = window.RTCPeerConnection;
  if (Native) {
    window.RTCPeerConnection = function (...args) {
      const pc = new Native(...args);
      connections.push(pc);
      return pc;
    };
    window.RTCPeerConnection.prototype = Native.prototype;
    Object.setPrototypeOf(window.RTCPeerConnection, Native);
  }

  const canvas = document.createElement('canvas');
  canvas.width = COLUMNS * CELL_PX;
  canvas.height = ROWS * CELL_PX;
  const patchCanvas = document.createElement('canvas');
  patchCanvas.width = patchCanvas.height = 4;
  const context = canvas.getContext('2d', { willReadFrequently: true });
  const patchContext = patchCanvas.getContext('2d', { willReadFrequently: true });

  const brightness = (data, at) => (data[at] * 2 + data[at + 1] * 5 + data[at + 2]) / 8;

  function decode(bits) {
    let at = 0;
    const take = (width) => {
      let value = 0;
      for (let i = 0; i < width; i++) value = value * 2 + (bits[at++] ? 1 : 0);
      return value;
    };
    if (take(8) !== MAGIC) return null;
    const code = {
      variant: take(4), phase: take(2), round: take(3), switchState: take(2), lastValid: take(1),
      lastVariant: take(4), lastRound: take(3), cpuTenths: take(12), memoryMb: take(12),
      gpuEncodePct: take(7), gpu3dPct: take(7),
    };
    let crc = 0;
    for (let i = 0; i < at; i++) {
      crc ^= bits[i] ? 0x80 : 0;
      crc = crc & 0x80 ? ((crc << 1) ^ 0x07) & 0xff : (crc << 1) & 0xff;
    }
    return take(8) === crc ? code : null;
  }

  // source: a video frame or an image of the host's screen.
  function readCode(source, width, height) {
    context.drawImage(source, CODE_LEFT * width, CODE_TOP * height, COLUMNS * CELL_WIDTH * width,
      ROWS * CELL_HEIGHT * height, 0, 0, canvas.width, canvas.height);
    const data = context.getImageData(0, 0, canvas.width, canvas.height).data;
    const bits = [];
    for (let row = 0; row < ROWS; row++) {
      for (let column = 0; column < COLUMNS; column++) {
        let sum = 0;
        for (let y = 4; y < 8; y++) {
          for (let x = 4; x < 8; x++) {
            sum += brightness(data, ((row * CELL_PX + y) * canvas.width + column * CELL_PX + x) * 4);
          }
        }
        bits.push(sum / 16 > 128);
      }
    }
    return decode(bits);
  }

  function readWhite(source, width, height) {
    patchContext.drawImage(source, PATCH.left * width, PATCH.top * height, PATCH.width * width,
      PATCH.height * height, 0, 0, 4, 4);
    const data = patchContext.getImageData(0, 0, 4, 4).data;
    let sum = 0;
    for (let i = 0; i < 16; i++) sum += brightness(data, i * 4);
    return sum / 16 > 128;
  }

  let video = null, code = null, codeAt = 0, frameAt = 0, white = false;
  let waiting = null, timer = null;
  let events = [];

  const measuring = (now) => code && code.phase === 1 && now - codeAt < 500;

  function click() {
    timer = null;
    const now = performance.now();
    if (waiting || !measuring(now) || !video.videoWidth) return;
    const stage = document.getElementById('stage') || video.parentElement;
    // Where the picture is inside the element, which letterboxes it.
    const box = video.getBoundingClientRect();
    const scale = Math.min(box.width / video.videoWidth, box.height / video.videoHeight);
    const width = video.videoWidth * scale, height = video.videoHeight * scale;
    const at = {
      bubbles: true, cancelable: true, view: window, button: 0, detail: 1,
      clientX: box.left + (box.width - width) / 2 + CLICK.x * width,
      clientY: box.top + (box.height - height) / 2 + CLICK.y * height,
    };
    waiting = { at: performance.now(), expect: !white, variant: code.variant, round: code.round };
    stage.dispatchEvent(new MouseEvent('mousedown', { ...at, buttons: 1 }));
    stage.dispatchEvent(new MouseEvent('mouseup', { ...at, buttons: 0 }));
  }

  // A random pause, so that clicks fall at every point of the frame interval.
  function clickSoon(delay) {
    if (timer === null) timer = setTimeout(click, delay + Math.random() * 120);
  }

  function onFrame() {
    const now = performance.now();
    frameAt = now;
    if (video.videoWidth) {
      const read = readCode(video, video.videoWidth, video.videoHeight);
      if (read) {
        code = read;
        codeAt = now;
      }
      white = readWhite(video, video.videoWidth, video.videoHeight);
      if (waiting) {
        const same = code && code.phase === 1 && code.variant === waiting.variant && code.round === waiting.round;
        if (!same) {
          waiting = null;
        } else if (white === waiting.expect) {
          events.push({ variant: waiting.variant, round: waiting.round, ms: now - waiting.at });
          waiting = null;
        } else if (now - waiting.at > MISS_MS) {
          events.push({ variant: waiting.variant, round: waiting.round, ms: -1 });
          waiting = null;
        }
      }
      if (!waiting && measuring(now)) clickSoon(130);
    }
    video.requestVideoFrameCallback(onFrame);
  }

  setInterval(() => {
    const found = document.getElementById('screen') || document.querySelector('video');
    if (found && found !== video) {
      video = found;
      video.requestVideoFrameCallback(onFrame);
    }
    // A click that no frame ever answers still counts.
    if (waiting && performance.now() - waiting.at > MISS_MS * 2) {
      events.push({ variant: waiting.variant, round: waiting.round, ms: -1 });
      waiting = null;
    }
  }, 500);

  async function statistics() {
    for (let i = connections.length - 1; i >= 0; i--) {
      const pc = connections[i];
      if (pc.connectionState !== 'connected') continue;
      const report = await pc.getStats();
      for (const entry of report.values()) {
        if (entry.type !== 'inbound-rtp' || entry.kind !== 'video') continue;
        return {
          connection: i,
          frames: entry.framesDecoded || 0,
          keyframes: entry.keyFramesDecoded || 0,
          bytes: entry.bytesReceived || 0,
          decodeSeconds: entry.totalDecodeTime || 0,
          jitterSeconds: entry.jitterBufferDelay || 0,
          jitterFrames: entry.jitterBufferEmittedCount || 0,
          freezes: entry.freezeCount || 0,
          freezeSeconds: entry.totalFreezesDuration || 0,
          lost: entry.packetsLost || 0,
          codec: (report.get(entry.codecId) || {}).mimeType || '',
        };
      }
    }
    return null;
  }

  window.__compare = {
    readCode,
    readWhite,
    // What happened since the last call.
    async poll() {
      const stats = await statistics();
      const now = performance.now();
      const fresh = code && now - codeAt < 1500 && now - frameAt < 1500;
      const drained = events;
      events = [];
      return { now, code: fresh ? code : null, events: drained, stats };
    },
  };
})();

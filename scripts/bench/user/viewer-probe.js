// Measures what you see on the VIEWER computer. Connect to the host, have pattern.html full
// screen there, then paste this whole file into the viewer page's developer console (F12).
// It takes about a minute. Do not touch the keyboard or mouse, or switch tabs, while it runs.
//
// It presses keys on the host itself and times, on this computer's clock alone, how long each
// press takes to show up in the picture; then it has the host scroll and counts the pictures
// that arrive. Nothing is sent anywhere: the result is printed in the console.
(async () => {
  const video = document.getElementById('screen');
  const stage = document.getElementById('stage');
  if (!video?.videoWidth) return console.error('No picture yet: connect first.');
  const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
  const canvas = new OffscreenCanvas(40, 1);
  const ctx = canvas.getContext('2d', { willReadFrequently: true });

  function decode() {
    ctx.imageSmoothingEnabled = false;
    ctx.drawImage(video, 0, 0, video.videoWidth, video.videoWidth / 40, 0, 0, 40, 1);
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

  const frames = [];
  let running = true;
  const step = (now, meta) => {
    const code = decode();
    if (code) frames.push({ t: meta.expectedDisplayTime, seq: code.seq, key: code.key });
    if (running) video.requestVideoFrameCallback(step);
  };
  video.requestVideoFrameCallback(step);

  function press(code, key) {
    for (const type of ['keydown', 'keyup']) {
      stage.dispatchEvent(new KeyboardEvent(type, { code, key, bubbles: true, cancelable: true }));
    }
  }
  const quantile = (values, q) => {
    if (!values.length) return null;
    const s = [...values].sort((a, b) => a - b);
    const pos = (s.length - 1) * q;
    const lo = Math.floor(pos);
    return Math.round((s[lo] + (s[Math.min(lo + 1, s.length - 1)] - s[lo]) * (pos - lo)) * 10) / 10;
  };

  stage.focus();
  press('KeyZ', 'z');
  await sleep(2000);
  if (!frames.length) {
    running = false;
    return console.error('The pattern is not visible. Is pattern.html full screen on this display?');
  }

  console.log('Input delay: 40 key presses...');
  const latencies = [];
  let gap = 7;
  for (let i = 0; i < 40; i++) {
    const want = (frames[frames.length - 1].key + 1) & 0xffff;
    const from = frames.length;
    const sent = performance.now();
    press('KeyA', 'a');
    let hit;
    while (!hit && performance.now() - sent < 3000) {
      await sleep(5);
      hit = frames.slice(from).find((f) => f.key === want);
    }
    if (hit) latencies.push(hit.t - sent);
    gap = (gap * 37 + 11) % 101;
    await sleep(150 + gap * 2);
  }

  console.log('Smoothness: 20 seconds of scrolling...');
  press('KeyS', 's');
  await sleep(3000);
  const quality0 = video.getVideoPlaybackQuality();
  const first = frames.length;
  await sleep(20000);
  const moving = frames.slice(first);
  const quality1 = video.getVideoPlaybackQuality();
  press('KeyZ', 'z');
  running = false;

  const shown = moving.filter((f, i) => i === 0 || f.seq !== moving[i - 1].seq);
  const gaps = shown.slice(1).map((f, i) => f.t - shown[i].t);
  const seconds = shown.length > 1 ? (shown[shown.length - 1].t - shown[0].t) / 1000 : 0;
  const painted = gaps.length ? (shown[shown.length - 1].seq - shown[0].seq + 65536) % 65536 : 0;
  const result = {
    picture: `${video.videoWidth}x${video.videoHeight}`,
    input_ms_median: quantile(latencies, 0.5),
    input_ms_p95: quantile(latencies, 0.95),
    presses_never_shown: 40 - latencies.length,
    scroll_fps: seconds ? Math.round((gaps.length / seconds) * 10) / 10 : 0,
    host_painted_fps: seconds ? Math.round((painted / seconds) * 10) / 10 : 0,
    frame_gap_ms_p95: quantile(gaps, 0.95),
    frame_gap_ms_longest: gaps.length ? Math.round(Math.max(...gaps)) : null,
    stalls_over_100ms: gaps.filter((g) => g > 100).length,
    frames_dropped_by_viewer: quality1.droppedVideoFrames - quality0.droppedVideoFrames,
  };
  console.table(result);
  console.log(JSON.stringify(result));
  return result;
})();

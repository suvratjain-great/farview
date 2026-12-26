#!/usr/bin/env node
// Runs two or more host builds under identical conditions and records what a viewer sees.
// See README.md. Needs root (network namespaces), sway, google-chrome, cc, wayland-scanner,
// wl-copy and Node 22. No npm packages.
import { execFileSync, spawn } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import readline from 'node:readline';
import { openChrome } from './cdp.mjs';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const args = parseArgs(process.argv.slice(2));
const WORK = args.work || '/tmp/fvbench';
const OUT = args.out || path.join(WORK, 'results.jsonl');
const [W, H] = (args.size || '1280x720').split('x').map(Number);
const REPS = Number(args.reps || 5);
const HOST_IP = '10.99.0.1';
const PORT = 7442;
const TOKEN = 'benchtoken0123456789abcdef';
const NS_H = 'fvb-h';
const NS_V = 'fvb-v';
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// delay and jitter are one-way milliseconds; loss is per packet in each direction.
export const PROFILES = {
  lan: { delay: 0.5, jitter: 0, loss: 0, rate: 0, queue: 100 },
  wifi: { delay: 3, jitter: 6, loss: 0.3, rate: 80, queue: 100 },
  wan: { delay: 25, jitter: 3, loss: 0, rate: 50, queue: 100 },
  lossy: { delay: 15, jitter: 2, loss: 1.5, rate: 50, queue: 100 },
  slow: { delay: 20, jitter: 2, loss: 0, rate: 6, queue: 200 },
  // The same average loss as "lossy", arriving in runs, as radio interference does.
  bursty: { delay: 15, jitter: 2, loss: 1.5, rate: 50, queue: 100, burst: 4 },
};

function parseArgs(argv) {
  const out = { build: [] };
  for (let i = 0; i < argv.length; i++) {
    const name = argv[i].replace(/^--/, '');
    if (name === 'build') {
      const [label, rest] = argv[++i].split('=');
      const [bin, web] = rest.split(',');
      out.build.push({ name: label, bin: path.resolve(bin), web: path.resolve(web) });
    } else if (name === 'keep-going' || name === 'keep-pictures' || name === 'audio' ||
      name === 'short') out[name] = true;
    else out[name] = argv[++i];
  }
  return out;
}

const run = (cmd, argv, opts) => execFileSync(cmd, argv, { stdio: 'pipe', ...opts }).toString();
const tryRun = (cmd, argv) => {
  try {
    run(cmd, argv);
  } catch {}
};

function compileHelpers() {
  const out = path.join(WORK, 'tools');
  fs.mkdirSync(out, { recursive: true });
  const xml = path.join(run('pkg-config', ['--variable=pkgdatadir', 'wayland-protocols']).trim(),
    'stable/xdg-shell/xdg-shell.xml');
  run('wayland-scanner', ['client-header', xml, path.join(out, 'xdg-shell-client-protocol.h')]);
  run('wayland-scanner', ['private-code', xml, path.join(out, 'xdg-shell-protocol.c')]);
  run('cc', ['-O2', '-Wall', '-o', path.join(out, 'bench_app'), path.join(HERE, 'bench_app.c'),
    path.join(out, 'xdg-shell-protocol.c'), '-I', out, '-lwayland-client']);
  run('cc', ['-O2', '-Wall', '-o', path.join(out, 'linksim'), path.join(HERE, 'linksim.c')]);
  return out;
}

// A child whose stdout lines are collected and can be waited for.
function lineChild(cmd, argv, opts = {}) {
  const child = spawn(cmd, argv, { stdio: ['pipe', 'pipe', 'inherit'], ...opts });
  const listeners = new Set();
  readline.createInterface({ input: child.stdout }).on('line', (line) => {
    for (const fn of listeners) fn(line);
  });
  child.send = (s) => child.stdin.write(s + '\n');
  child.onLine = (fn) => listeners.add(fn);
  child.expect = (re, ms = 5000) => new Promise((resolve, reject) => {
    const timer = setTimeout(() => reject(new Error(`timeout waiting for ${re}`)), ms);
    const fn = (line) => {
      if (!re.test(line)) return;
      clearTimeout(timer);
      listeners.delete(fn);
      resolve(line);
    };
    listeners.add(fn);
  });
  return child;
}

function teardownNet() {
  tryRun('ip', ['netns', 'del', NS_H]);
  tryRun('ip', ['netns', 'del', NS_V]);
}

async function setupNet(tools) {
  teardownNet();
  run('ip', ['netns', 'add', NS_H]);
  run('ip', ['netns', 'add', NS_V]);
  const link = lineChild(path.join(tools, 'linksim'), []);
  await link.expect(/^ready/);
  for (const [dev, ns, ip] of [['fvh0', NS_H, HOST_IP], ['fvv0', NS_V, '10.99.0.2']]) {
    run('ip', ['link', 'set', dev, 'netns', ns]);
    run('ip', ['-n', ns, 'addr', 'add', `${ip}/24`, 'dev', dev]);
    run('ip', ['-n', ns, 'link', 'set', dev, 'mtu', '1500', 'up']);
    run('ip', ['-n', ns, 'link', 'set', 'lo', 'up']);
  }
  return link;
}

async function setProfile(link, profile, seed) {
  const p = PROFILES[profile];
  const ok = link.expect(/^ok/);
  link.send(`set ${p.delay} ${p.jitter} ${p.loss} ${p.rate} ${p.queue} ${seed} ${p.burst || 1}`);
  await ok;
}

// Both builds are served the way they are packaged: through their own tree's minifier.
function stageWeb(build) {
  const script = path.join(build.web, '..', 'scripts', 'minify-web.py');
  if (!fs.existsSync(script)) return build.web;
  const out = path.join(WORK, 'web-staged-' + build.name);
  fs.rmSync(out, { recursive: true, force: true });
  fs.cpSync(build.web, out, { recursive: true });
  run('python3', [script, out]);
  return out;
}

async function startSway() {
  const xdg = path.join(WORK, 'xdg');
  fs.rmSync(xdg, { recursive: true, force: true });
  fs.mkdirSync(xdg, { recursive: true, mode: 0o700 });
  const conf = path.join(WORK, 'sway.conf');
  fs.writeFileSync(conf, `output HEADLESS-1 mode ${W}x${H}@60Hz\ndefault_border none\n` +
    'focus_follows_mouse no\n');
  const env = {
    PATH: process.env.PATH, HOME: WORK, XDG_RUNTIME_DIR: xdg, XDG_SESSION_TYPE: 'wayland',
    WLR_BACKENDS: 'headless', WLR_LIBINPUT_NO_DEVICES: '1', WLR_RENDERER: 'pixman',
  };
  const log = fs.openSync(path.join(WORK, 'sway.log'), 'w');
  const sway = spawn('sway', ['-c', conf], { env, stdio: ['ignore', log, log] });
  for (let i = 0; i < 100; i++) {
    await sleep(100);
    const names = fs.readdirSync(xdg);
    const display = names.find((n) => /^wayland-\d+$/.test(n));
    const sock = names.find((n) => n.startsWith('sway-ipc.') && n.endsWith('.sock'));
    if (display && sock) {
      await sleep(500);
      return { proc: sway, env: { ...env, WAYLAND_DISPLAY: display, SWAYSOCK: path.join(xdg, sock) } };
    }
  }
  throw new Error('sway did not start; see ' + path.join(WORK, 'sway.log'));
}

// A private PipeWire session with a silent null sink, so that sessions carry audio as they do
// by default. Without it the host finds no audio server and streams video only.
async function startAudio(env) {
  const log = fs.openSync(path.join(WORK, 'pipewire.log'), 'w');
  // No Bluetooth: the session manager exits where there is no logind.
  const config = path.join(WORK, 'audio-config');
  fs.mkdirSync(path.join(config, 'wireplumber', 'bluetooth.lua.d'), { recursive: true });
  fs.writeFileSync(path.join(config, 'wireplumber', 'bluetooth.lua.d', '51-off.lua'),
    'bluez_monitor.enabled = false\nbluez_midi_monitor.enabled = false\n');
  const script = 'pipewire & sleep 1.5; wireplumber & sleep 2; ' +
    "pw-cli create-node adapter '{ factory.name=support.null-audio-sink node.name=benchsink " +
    "media.class=Audio/Sink object.linger=true audio.position=[FL,FR] priority.session=2000 }'; wait";
  const proc = spawn('dbus-run-session', ['--', 'sh', '-c', script],
    { env: { ...env, XDG_CONFIG_HOME: config }, stdio: ['ignore', log, log], detached: true });
  await sleep(5000);
  return { stop: () => { try { process.kill(-proc.pid, 'SIGKILL'); } catch {} } };
}

async function startApp(tools, env) {
  const app = lineChild(path.join(tools, 'bench_app'), [], { env });
  app.commits = [];
  app.keyTimes = [];
  app.onLine((line) => {
    const f = line.split(' ');
    if (f[0] === 'C') app.commits.push({ seq: +f[1], key: +f[2], wall: +f[3] / 1000 });
    else if (f[0] === 'K') app.keyTimes.push({ key: +f[1], wall: +f[2] / 1000 });
  });
  await app.expect(/^C /);
  return app;
}

function startHost(build, env, label) {
  const home = path.join(WORK, 'home-' + label);
  fs.mkdirSync(home, { recursive: true });
  const log = fs.openSync(path.join(WORK, `host-${label}.log`), 'a');
  const hostEnv = ['env', '-i', ...Object.entries({ ...env, HOME: home }).map(([k, v]) => `${k}=${v}`)];
  return spawn('ip', ['netns', 'exec', NS_H, ...hostEnv, build.bin, 'up', '--port', String(PORT),
    '--web-dir', build.web, '--direct', '--token', TOKEN, '--no-serve'],
  { stdio: ['ignore', log, log] });
}

async function hostReady() {
  for (let i = 0; i < 200; i++) {
    try {
      run('ip', ['netns', 'exec', NS_V, 'curl', '-fsS', '-m', '1', '--noproxy', '*', '-o', '/dev/null',
        '-H', `Authorization: Bearer ${TOKEN}`, `http://${HOST_IP}:${PORT}/?token=${TOKEN}`]);
      return Date.now();
    } catch {
      await sleep(50);
    }
  }
  throw new Error('host did not come up');
}

const stopChild = (child, signal = 'SIGTERM') => new Promise((resolve) => {
  if (child.exitCode !== null || child.signalCode !== null) return resolve();
  const timer = setTimeout(() => child.kill('SIGKILL'), 4000);
  child.once('exit', () => {
    clearTimeout(timer);
    resolve();
  });
  child.kill(signal);
});

// CPU seconds used so far by a process (all threads) and its reaped children, and its RSS.
function procUsage(pid) {
  const stat = fs.readFileSync(`/proc/${pid}/stat`, 'utf8');
  const f = stat.slice(stat.lastIndexOf(')') + 2).split(' ');
  const cpu = (Number(f[11]) + Number(f[12]) + Number(f[13]) + Number(f[14])) / 100;
  const status = fs.readFileSync(`/proc/${pid}/status`, 'utf8');
  const kb = (k) => Number(new RegExp(k + ':\\s+(\\d+)').exec(status)?.[1] || 0);
  return { cpu, rssMB: kb('VmRSS') / 1024, peakMB: kb('VmHWM') / 1024 };
}

const quantile = (values, q) => {
  if (!values.length) return null;
  const s = [...values].sort((a, b) => a - b);
  const pos = (s.length - 1) * q;
  const lo = Math.floor(pos);
  return s[lo] + (s[Math.min(lo + 1, s.length - 1)] - s[lo]) * (pos - lo);
};

const url = `http://${HOST_IP}:${PORT}/?token=${TOKEN}`;

async function openViewer(n) {
  const profile = path.join(WORK, 'chrome-' + n);
  fs.rmSync(profile, { recursive: true, force: true });
  const chrome = await openChrome(['ip', 'netns', 'exec', NS_V], [
    '--headless=new', '--no-sandbox', `--user-data-dir=${profile}`, '--no-first-run',
    '--autoplay-policy=no-user-gesture-required', `--window-size=${W},${H}`, '--no-proxy-server',
    `--unsafely-treat-insecure-origin-as-secure=http://${HOST_IP}:${PORT}`,
    '--disable-background-timer-throttling', '--disable-renderer-backgrounding',
    '--disable-background-networking', '--disable-component-update',
  ]);
  chrome.profile = profile;
  await chrome.page.send('Page.addScriptToEvaluateOnNewDocument',
    { source: fs.readFileSync(path.join(HERE, 'probe.js'), 'utf8') });
  return chrome;
}

async function waitFor(page, expr, ms, label) {
  const end = Date.now() + ms;
  while (Date.now() < end) {
    try {
      const v = await page.eval(expr);
      if (v) return v;
    } catch {}
    await sleep(50);
  }
  throw new Error('timeout: ' + label);
}

async function firstPicture(page) {
  await page.send('Page.navigate', { url });
  await sleep(100);
  return waitFor(page, 'window.__bench?.frames[0]?.t', 30000, 'first picture');
}

// Latency and smoothness of screen changes committed between two wall times.
function screenMetrics(app, frames, offset, from, to) {
  const commits = app.commits.filter((c) => c.wall >= from && c.wall <= to);
  const shown = new Map();
  for (const f of frames) if (!shown.has(f.seq)) shown.set(f.seq, f.t + offset);
  const lat = [];
  const times = [];
  for (const c of commits) {
    const at = shown.get(c.seq);
    if (at === undefined || at < c.wall - 5 || at > c.wall + 5000) continue;
    lat.push(at - c.wall);
    times.push(at);
  }
  times.sort((a, b) => a - b);
  const gaps = times.slice(1).map((t, i) => t - times[i]);
  return { commits: commits.length, lat, gaps, seconds: (to - from) / 1000 };
}

const delta = (a, b, k) => (b?.[k] ?? 0) - (a?.[k] ?? 0);

function rtcMetrics(m, prefix, before, after) {
  if (!before || !after) return;
  const secs = (after.t - before.t) / 1000;
  const frames = delta(before, after, 'framesDecoded');
  const emitted = delta(before, after, 'jitterBufferEmittedCount');
  if (args.audio) {
    m[`${prefix}.audio_packets_per_s`] = delta(before, after, 'audioPackets') / secs;
    m[`${prefix}.audio_concealed_samples_per_s`] = delta(before, after, 'audioConcealed') / secs;
    const samples = delta(before, after, 'audioEmitted');
    if (samples > 0) m[`${prefix}.audio_buffer_ms`] = (delta(before, after, 'audioDelay') * 1000) / samples;
  }
  if (after.jitterTarget !== null) m[`${prefix}.jitter_target_ms`] = after.jitterTarget;
  m[`${prefix}.mbit`] = (delta(before, after, 'bytesReceived') * 8) / secs / 1e6;
  if (emitted > 0) m[`${prefix}.jitter_buffer_ms`] = (delta(before, after, 'jitterBufferDelay') * 1000) / emitted;
  if (frames > 0) {
    if (delta(before, after, 'qpSum') > 0) m[`${prefix}.qp`] = delta(before, after, 'qpSum') / frames;
    m[`${prefix}.decode_ms`] = (delta(before, after, 'totalDecodeTime') * 1000) / frames;
  }
  m[`${prefix}.frames_dropped`] = delta(before, after, 'framesDropped');
  m[`${prefix}.freezes`] = delta(before, after, 'freezeCount');
  m[`${prefix}.freeze_s`] = delta(before, after, 'totalFreezesDuration');
  m[`${prefix}.keyframes`] = delta(before, after, 'keyFramesDecoded');
}

function usageMetrics(m, prefix, a, b, secs) {
  m[`${prefix}.host_cpu_pct`] = ((b.cpu - a.cpu) / secs) * 100;
  m[`${prefix}.host_rss_mb`] = b.rssMB;
}

async function phase(ctx, prefix, seconds, warm, body) {
  const { page, app, host, m } = ctx;
  await sleep(warm * 1000);
  const before = await page.eval('window.__bench.stats()');
  const u0 = procUsage(host.pid);
  const from = Date.now();
  if (body) await body(seconds);
  else await sleep(seconds * 1000);
  const to = Date.now();
  const u1 = procUsage(host.pid);
  const after = await page.eval('window.__bench.stats()');
  await sleep(700);
  usageMetrics(m, prefix, u0, u1, (to - from) / 1000);
  rtcMetrics(m, prefix, before, after);
  const frames = await page.eval('window.__bench.frames');
  const offset = await page.eval('window.__bench.wallOffset()');
  return { ...screenMetrics(app, frames, offset, from, to - 200), frames, offset, from, to };
}

async function idlePhase(ctx) {
  ctx.app.send('mode idle');
  const s = await phase(ctx, 'idle', args.short ? 8 : 14, args.short ? 1 : 2);
  ctx.m['idle.latency_ms_p50'] = quantile(s.lat, 0.5);
  ctx.m['idle.latency_ms_p95'] = quantile(s.lat, 0.95);
  ctx.m['idle.changes_missed_pct'] = s.commits ? 100 * (1 - s.lat.length / s.commits) : null;
}

async function inputPhase(ctx) {
  const { page, app, m } = ctx;
  app.send('mode static');
  await sleep(1500);
  const keys0 = await page.eval('window.__bench.keys.length');
  const app0 = app.keyTimes.length ? app.keyTimes[app.keyTimes.length - 1].key : 0;
  const presses = args.short ? 24 : 40;
  let n = 0;
  await phase(ctx, 'input', 0, 0, async () => {
    let gap = 7;
    for (let i = 0; i < presses; i++) {
      for (const type of ['keyDown', 'keyUp']) {
        await page.send('Input.dispatchKeyEvent', {
          type, code: 'KeyA', key: 'a', windowsVirtualKeyCode: 65, ...(type === 'keyDown' ? { text: 'a' } : {}),
        });
      }
      n++;
      gap = (gap * 37 + 11) % 101; // the same "random" spacing in every run
      await sleep(220 + gap * 2);
    }
    await sleep(800);
  });
  const sent = (await page.eval('window.__bench.keys')).slice(keys0);
  const frames = await page.eval('window.__bench.frames');
  const offset = await page.eval('window.__bench.wallOffset()');
  const lat = [];
  const toHost = [];
  for (let i = 0; i < Math.min(n, sent.length); i++) {
    const want = (app0 + i + 1) & 0xffff;
    const hit = frames.find((f) => f.key === want && f.t >= sent[i]);
    if (hit && hit.t - sent[i] < 3000) lat.push(hit.t - sent[i]);
    const got = app.keyTimes.find((k) => k.key === want);
    if (got) toHost.push(got.wall - (sent[i] + offset));
  }
  m['input.to_screen_ms_p50'] = quantile(lat, 0.5);
  m['input.to_screen_ms_p95'] = quantile(lat, 0.95);
  m['input.to_host_app_ms_p50'] = quantile(toHost, 0.5);
  m['input.lost_pct'] = 100 * (1 - lat.length / n);
  // The screen is deliberately still between presses: these would only describe that.
  for (const k of ['mbit', 'freezes', 'freeze_s', 'jitter_buffer_ms']) delete m['input.' + k];
}

async function scrollPhase(ctx) {
  ctx.app.send('mode scroll');
  const s = await phase(ctx, 'scroll', args.short ? 10 : 15, args.short ? 3 : 4);
  const m = ctx.m;
  m['scroll.latency_ms_p50'] = quantile(s.lat, 0.5);
  m['scroll.latency_ms_p95'] = quantile(s.lat, 0.95);
  m['scroll.fps'] = s.lat.length / s.seconds;
  m['scroll.source_fps'] = s.commits / s.seconds;
  m['scroll.frames_missed_pct'] = s.commits ? 100 * (1 - s.lat.length / s.commits) : null;
  m['scroll.gap_ms_p95'] = quantile(s.gaps, 0.95);
  m['scroll.gap_ms_max'] = s.gaps.length ? Math.max(...s.gaps) : null;
  m['scroll.stalls_over_100ms'] = s.gaps.filter((g) => g > 100).length;
  ctx.app.send('mode static');
}

// Picture quality of a still screen: luma PSNR of what the viewer shows against the source.
async function qualityPhase(ctx) {
  const { page, app, m } = ctx;
  const ppm = path.join(WORK, 'source.ppm');
  app.send('mode static');
  await sleep(2500);
  const done = app.expect(/^D/);
  app.send('dump ' + ppm);
  await done;
  // Compared at the source's size, so a stream that was downscaled is charged for it.
  const got = await page.eval(`(() => {
    const v = document.getElementById('screen');
    const c = new OffscreenCanvas(${W}, ${H});
    const g = c.getContext('2d', { willReadFrequently: true });
    g.imageSmoothingQuality = 'high';
    g.drawImage(v, 0, 0, ${W}, ${H});
    const d = g.getImageData(0, 0, ${W}, ${H}).data;
    const y = new Uint8Array(${W} * ${H});
    for (let i = 0; i < y.length; i++) y[i] = (d[i*4] * 54 + d[i*4+1] * 183 + d[i*4+2] * 19) >> 8;
    let s = '';
    for (let i = 0; i < y.length; i += 32768) s += String.fromCharCode.apply(null, y.subarray(i, i + 32768));
    return { w: v.videoWidth, y: btoa(s) };
  })()`);
  const raw = fs.readFileSync(ppm);
  let off = 0;
  for (let lines = 0; lines < 3; off++) if (raw[off] === 10) lines++;
  m['quality.stream_width'] = got.w;
  const y = Buffer.from(got.y, 'base64');
  if (args['keep-pictures']) fs.writeFileSync(path.join(WORK, `shown-${m.build || ctx.label}.pgm`), Buffer.concat([Buffer.from(`P5\n${W} ${H}\n255\n`), y]));
  let se = 0;
  for (let i = 0; i < W * H; i++) {
    const p = off + i * 3;
    const ref = (raw[p] * 54 + raw[p + 1] * 183 + raw[p + 2] * 19) >> 8;
    se += (ref - y[i]) ** 2;
  }
  m['quality.still_psnr_db'] = 10 * Math.log10((255 * 255) / Math.max(se / (W * H), 1e-6));
}

async function transferPhase(ctx) {
  const { page, m, env } = ctx;
  const mb = Number(args['transfer-mb'] || 12);
  ctx.app.send('mode idle');
  const up = await page.eval(`(async () => {
    const data = new Uint8Array(${mb} * 1048576);
    for (let i = 0; i < data.length; i += 65536) crypto.getRandomValues(data.subarray(i, i + 65536));
    const t = performance.now();
    const r = await fetch('/api/files/upload', { method: 'POST', body: new Blob([data]),
      headers: { 'X-Filename': 'bench.bin', 'X-Destination': 'downloads' } });
    await r.text();
    return { ok: r.ok, status: r.status, s: (performance.now() - t) / 1000 };
  })()`, 180000);
  if (up.ok) m['file.upload_mbit'] = (mb * 8.388608) / up.s;
  else m['file.upload_error'] = up.status;

  const file = path.join(WORK, 'download.bin');
  if (!fs.existsSync(file) || fs.statSync(file).size !== mb * 1048576) {
    run('dd', ['if=/dev/urandom', 'of=' + file, 'bs=1M', 'count=' + mb]);
  }
  await page.eval('window.__bench.clips.length = 0');
  const copy = spawn('wl-copy', ['--foreground', '--type', 'text/uri-list', `file://${file}\r\n`],
    { env, stdio: 'ignore' });
  try {
    await waitFor(page, `window.__bench.clips.find((c) => c.size === ${mb * 1048576})`, 20000,
      'clipboard file offer');
    const down = await page.eval(`(async () => {
      const c = window.__bench.clips.find((c) => c.size === ${mb * 1048576});
      const t = performance.now();
      const r = await fetch('/api/files/download?token=' + c.token);
      const n = (await r.arrayBuffer()).byteLength;
      return { ok: r.ok, n, s: (performance.now() - t) / 1000 };
    })()`, 180000);
    if (down.ok && down.n === mb * 1048576) m['file.download_mbit'] = (mb * 8.388608) / down.s;
  } finally {
    await stopChild(copy, 'SIGKILL');
  }
}

// Runs the script people paste into their own viewer, to check that it works.
async function userProbePhase(ctx) {
  ctx.app.send('mode static');
  await sleep(1500);
  const source = fs.readFileSync(path.join(HERE, 'user', 'viewer-probe.js'), 'utf8');
  const result = await ctx.page.eval(source, 180000);
  for (const [key, value] of Object.entries(result || {})) ctx.m['userprobe.' + key] = value;
}

async function restartPhase(ctx, downtime) {
  const { page, app, m, build, env, label } = ctx;
  app.send('mode idle');
  await sleep(1500);
  await stopChild(ctx.host);
  await sleep(downtime * 1000);
  const last = await page.eval('window.__bench.frames.length');
  ctx.host = startHost(build, env, label);
  const ready = await hostReady();
  const offset = await page.eval('window.__bench.wallOffset()');
  try {
    const t = await waitFor(page, `window.__bench.frames[${last}]?.t`, 150000, 'picture after restart');
    m[`restart.${downtime}s_recover_ms`] = Math.max(0, t + offset - ready);
  } catch {
    m[`restart.${downtime}s_recover_ms`] = null;
    m[`restart.${downtime}s_failed`] = 1;
  }
}

// The network disappears for a while (Wi-Fi roaming, a sleeping laptop) and comes back.
async function blackoutPhase(ctx, seconds, profile, rep) {
  const { page, app, m, link } = ctx;
  app.send('mode idle');
  await sleep(2000);
  const p = PROFILES[profile];
  let ok = link.expect(/^ok/);
  link.send(`set ${p.delay} 0 100 0 ${p.queue} 1`);
  await ok;
  await sleep(seconds * 1000);
  const last = await page.eval('window.__bench.frames.length');
  await setProfile(link, profile, rep + 1);
  const restored = Date.now();
  const offset = await page.eval('window.__bench.wallOffset()');
  try {
    const t = await waitFor(page, `window.__bench.frames[${last}]?.t`, 90000, 'picture after blackout');
    m[`blackout.${seconds}s_recover_ms`] = Math.max(0, t + offset - restored);
  } catch {
    m[`blackout.${seconds}s_recover_ms`] = null;
    m[`blackout.${seconds}s_failed`] = 1;
  }
}

async function oneRun(tools, sway, link, build, profile, rep, scenarios, serial) {
  const label = build.name;
  const m = {};
  await setProfile(link, profile, rep + 1);
  const app = await startApp(tools, sway.env);
  const ctx = { app, m, build, env: sway.env, label, link };
  let chrome;
  try {
    ctx.host = startHost(build, sway.env, label);
    await hostReady();
    chrome = await openViewer(serial % 4);
    ctx.page = chrome.page;
    const ttfp = [];
    for (let i = 0; i < 4; i++) {
      app.send('mode idle');
      ttfp.push(await firstPicture(ctx.page));
      await sleep(400);
    }
    m['connect.first_picture_cold_ms'] = ttfp[0];
    m['connect.first_picture_ms'] = quantile(ttfp.slice(1), 0.5);
    if (scenarios.has('idle')) await idlePhase(ctx);
    if (scenarios.has('input')) await inputPhase(ctx);
    if (scenarios.has('scroll')) await scrollPhase(ctx);
    if (scenarios.has('quality')) await qualityPhase(ctx);
    if (scenarios.has('files')) await transferPhase(ctx);
    if (scenarios.has('userprobe')) await userProbePhase(ctx);
    if (scenarios.has('blackout')) {
      if (!args.short) await blackoutPhase(ctx, 3, profile, rep);
      await blackoutPhase(ctx, 12, profile, rep);
    }
    if (scenarios.has('restart')) {
      await restartPhase(ctx, 3);
      if (!args.short) await restartPhase(ctx, 20);
    }
    m['host.peak_rss_mb'] = procUsage(ctx.host.pid).peakMB;
    const stats = link.expect(/^stats/);
    link.send('stats');
    const [, sent, lost, overflow] = (await stats).split(' ').map(Number);
    m['link.to_viewer_packets'] = sent;
    m['link.to_viewer_dropped_pct'] = (100 * (lost + overflow)) / Math.max(sent, 1);
  } finally {
    if (chrome) await chrome.close();
    if (ctx.host) await stopChild(ctx.host);
    await stopChild(app, 'SIGKILL');
  }
  return m;
}

async function main() {
  if (args.build.length < 1) {
    console.error('usage: run.mjs --build name=/path/to/host,/path/to/web [--build ...]\n' +
      '  [--profiles lan,wan,...] [--reps 5] [--scenarios idle,input,scroll,quality,files,restart]\n' +
      '  [--short] [--audio] [--size 1280x720] [--out results.jsonl] [--work /tmp/fvbench]');
    process.exit(2);
  }
  fs.mkdirSync(WORK, { recursive: true });
  const tools = compileHelpers();
  for (const build of args.build) build.web = stageWeb(build);
  const link = await setupNet(tools);
  const sway = await startSway();
  const audio = args.audio ? await startAudio(sway.env) : null;
  const profiles = (args.profiles || 'lan').split(',');
  const scenarios = new Set((args.scenarios || 'idle,input,scroll,quality').split(','));
  let serial = 0;
  const stop = async () => {
    audio?.stop();
    await stopChild(sway.proc);
    link.kill('SIGKILL');
    teardownNet();
  };
  for (const signal of ['SIGINT', 'SIGTERM', 'SIGHUP']) {
    process.on(signal, () => stop().then(() => process.exit(130)));
  }
  try {
    for (let rep = 0; rep < REPS; rep++) {
      for (const profile of profiles) {
        // Alternate which build goes first, so drift and noise land on both equally.
        const order = rep % 2 ? [...args.build].reverse() : args.build;
        for (const build of order) {
          const started = Date.now();
          const load = os.loadavg()[0];
          let m;
          let error;
          try {
            m = await oneRun(tools, sway, link, build, profile, rep, scenarios, serial++);
          } catch (e) {
            error = String(e.message || e);
            if (!args['keep-going']) throw e;
          }
          fs.appendFileSync(OUT, JSON.stringify({
            build: build.name, profile, rep, size: `${W}x${H}`, audio: Boolean(args.audio), load, m, error,
          }) + '\n');
          console.log(`rep ${rep} ${profile} ${build.name} ${((Date.now() - started) / 1000).toFixed(0)}s` +
            (error ? ' ERROR ' + error : ''));
        }
      }
    }
  } finally {
    await stop();
  }
}

await main();
process.exit(0);

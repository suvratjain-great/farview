// A real session against the Linux host on an Xorg display: picture, mouse, keyboard,
// pointer shape, sound, scrolling and clipboard, driven through headless Chrome.
// Needs Xvfb, xterm, xdotool, xev, xsetroot, xclip, pulseaudio, pactl, paplay, python3,
// google-chrome and the DMZ cursor theme. FARVIEW_BIN names the host binary.
import { spawn, execFileSync, execSync } from 'node:child_process';
import fs from 'node:fs';
import zlib from 'node:zlib';
import os from 'node:os';
import path from 'node:path';
import { openChrome } from '../../scripts/bench/cdp.mjs';
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const ROOT = path.resolve(path.dirname(new URL(import.meta.url).pathname), '../..');
const BIN = process.env.FARVIEW_BIN || path.join(ROOT, 'build-linux/farview');
const T = fs.mkdtempSync(path.join(os.tmpdir(), 'fv-x11-'));
const PORT = 7462, TOKEN = 'x11token0123456789abcdefgh';
const DISPLAY = ':99';
const env = { ...process.env, DISPLAY, XDG_SESSION_TYPE: 'x11', HOME: `${T}/home`, XDG_RUNTIME_DIR: `${T}/run`, XCURSOR_THEME: 'DMZ-White', LANG: 'C.UTF-8' };
delete env.WAYLAND_DISPLAY;
fs.mkdirSync(`${T}/home`);
fs.mkdirSync(`${T}/run`, { mode: 0o700 });
const kids = [];
const run = (cmd, args, log) => { const fd = fs.openSync(`${T}/${log}.log`, 'w'); const c = spawn(cmd, args, { env, stdio: ['ignore', fd, fd] }); kids.push(c); return c; };
const x = (cmd) => execSync(cmd, { env, encoding: 'utf8', timeout: 10000 });
let fails = 0;
const check = (name, ok, extra = '') => { console.log(`${ok ? 'PASS' : 'FAIL'} ${name} ${extra}`); if (!ok) fails++; };
let chrome;
try {
  run('Xvfb', [DISPLAY, '-screen', '0', '1280x720x24', '-nolisten', 'tcp', '-noreset'], 'xvfb'); await sleep(800);
  x('xsetroot -solid "#2060c0"');
  run('xterm', ['-geometry', '80x20+40+40', '-fa', 'DejaVu Sans Mono', '-fs', '12', '-e', 'sh', '-c', 'stty -ixon; cat > "$0"', `${T}/typed.txt`], 'xterm');
  run('pulseaudio', ['-n', '--daemonize=no', '--exit-idle-time=-1', '--use-pid-file=no', '-L', 'module-native-protocol-unix', '-L', 'module-null-sink sink_name=testsink'], 'pulse'); await sleep(1500);
  execSync('pactl set-default-sink testsink', { env });
  const host = run(BIN, ['up', '--port', String(PORT), '--web-dir', path.join(ROOT, 'web'), '--direct', '--token', TOKEN, '--no-serve'], 'host');
  await sleep(1500);
  chrome = await openChrome([], ['--headless=new', '--no-sandbox', `--user-data-dir=${T}/chrome`, '--no-first-run',
    '--autoplay-policy=no-user-gesture-required', '--window-size=1280,800', '--no-proxy-server']);
  const page = chrome.page;
  await page.send('Page.addScriptToEvaluateOnNewDocument', { source: `window.__pcs=[];const P=window.RTCPeerConnection;window.RTCPeerConnection=class extends P{constructor(...a){super(...a);window.__pcs.push(this)}};` });
  await page.send('Page.navigate', { url: `http://127.0.0.1:${PORT}/?token=${TOKEN}` });
  const waitFor = async (expr, ms) => { const end = Date.now() + ms; while (Date.now() < end) { try { const v = await page.eval(expr); if (v) return v; } catch {} await sleep(100); } return null; };
  const size = await waitFor(`(()=>{const v=document.getElementById('screen'); return v&&v.videoWidth? v.videoWidth+'x'+v.videoHeight : null})()`, 25000);
  check('video arrives', !!size, String(size));
  if (!size) {
    console.log('viewer says:', await page.eval(`(document.getElementById('connection')?.innerText || '').slice(0, 600)`));
    console.log('host says:', await page.eval(`fetch('/api/status',{headers:{'Authorization':'Bearer ${TOKEN}'}}).then(r=>r.text())`));
    console.log(fs.readFileSync(`${T}/host.log`, 'utf8'));
  }
  await sleep(1500);
  const geo = () => page.eval(`(()=>{const v=document.getElementById('screen');const r=v.getBoundingClientRect();const s=Math.min(r.width/1280,r.height/720);return {x:r.left+(r.width-1280*s)/2,y:r.top+(r.height-720*s)/2,s}})()`);
  const pixel = async (hx, hy) => { const g = await geo(); const shot = await page.send('Page.captureScreenshot', { format: 'png', clip: { x: g.x + hx*g.s, y: g.y + hy*g.s, width: 1, height: 1, scale: 1 } }); const b = Buffer.from(shot.data, 'base64'); let o = 8, idat = []; while (o < b.length) { const n = b.readUInt32BE(o); if (b.toString('ascii', o+4, o+8) === 'IDAT') idat.push(b.subarray(o+8, o+8+n)); o += 12 + n; } const raw = zlib.inflateSync(Buffer.concat(idat)); return [raw[1], raw[2], raw[3]]; };
  const bg = await pixel(1200, 650);
  check('picture shows the X desktop', Math.abs(bg[0]-32)<12 && Math.abs(bg[1]-96)<12 && Math.abs(bg[2]-192)<14, JSON.stringify(bg));
  // live update
  x('xsetroot -solid "#20a040"'); await sleep(1500);
  const bg2 = await pixel(1200, 650);
  check('picture updates when the screen changes', bg2[1] > 130 && bg2[2] < 100, JSON.stringify(bg2));
  // mouse
  const rect = await geo();
  const at = (hx, hy) => ({ x: rect.x + hx * rect.s, y: rect.y + hy * rect.s });
  const mouse = (type, hx, hy, extra = {}) => page.send('Input.dispatchMouseEvent', { type, ...at(hx, hy), ...extra });
  await mouse('mouseMoved', 300, 200); await sleep(100); await mouse('mouseMoved', 640, 500); await sleep(500);
  const loc = x('xdotool getmouselocation --shell');
  const mx = +/X=(\d+)/.exec(loc)[1], my = +/Y=(\d+)/.exec(loc)[1];
  check('mouse moves to the clicked spot', Math.abs(mx-640)<=3 && Math.abs(my-500)<=3, `${mx},${my}`);
  // click into the xterm, then type
  await mouse('mouseMoved', 200, 150); await sleep(200);
  await mouse('mousePressed', 200, 150, { button: 'left', clickCount: 1, buttons: 1 });
  await mouse('mouseReleased', 200, 150, { button: 'left', clickCount: 1, buttons: 0 });
  await sleep(400);
  const key = async (code, k, mods = {}, hold = 0) => {
    await page.eval(`document.getElementById('stage').dispatchEvent(new KeyboardEvent('keydown', ${JSON.stringify({ code, key: k, bubbles: true, cancelable: true, ...mods })}))`);
    if (hold) await sleep(hold);
    await page.eval(`document.getElementById('stage').dispatchEvent(new KeyboardEvent('keyup', ${JSON.stringify({ code, key: k, bubbles: true, cancelable: true, ...mods })}))`);
    await sleep(40);
  };
  for (const ch of 'hello') await key('Key' + ch.toUpperCase(), ch);
  await key('ShiftLeft', 'Shift', { shiftKey: true });
  await key('KeyA', 'A', { shiftKey: true });
  await key('Digit1', '!', { shiftKey: true });
  await key('Enter', 'Enter');
  // a held key, sent the way a browser sends it: one press, then repeats
  const ev = (type, repeat) => page.eval(`document.getElementById('stage').dispatchEvent(new KeyboardEvent('${type}', {code:'KeyZ',key:'z',repeat:${repeat},bubbles:true,cancelable:true}))`);
  await ev('keydown', false); await sleep(250);
  for (let i = 0; i < 10; i++) { await ev('keydown', true); await sleep(33); }
  await ev('keyup', false); await sleep(1500);
  await key('Enter', 'Enter');
  await sleep(500);
  const typed = fs.readFileSync(`${T}/typed.txt`, 'utf8');
  check('typing reaches the app', typed.startsWith('helloA!\n'), JSON.stringify(typed.slice(0, 40)));
  const zs = typed.split('\n')[1] || '';
  check('held key repeats at the viewer rate and stops on release', /^z{10,14}$/.test(zs), `${zs.length} z's`);
  await mouse('mouseMoved', 210, 160); await sleep(700);
  const shape = await page.eval(`[document.getElementById('stage'), document.getElementById('screen')].map((e)=>getComputedStyle(e).cursor).join('|')`);
  check('pointer shape follows the host (text cursor over the terminal)', /text/.test(shape), shape);
  await key('ControlLeft', 'Control', { ctrlKey: true }).catch(()=>{});
  const down = (code, k, m) => page.eval(`document.getElementById('stage').dispatchEvent(new KeyboardEvent('keydown', ${JSON.stringify({ code, key: k, bubbles: true, cancelable: true, ...m })}))`);
  const up = (code, k, m) => page.eval(`document.getElementById('stage').dispatchEvent(new KeyboardEvent('keyup', ${JSON.stringify({ code, key: k, bubbles: true, cancelable: true, ...m })}))`);
  for (const ch of 'junk') await key('Key' + ch.toUpperCase(), ch);
  await down('ControlLeft', 'Control', { ctrlKey: true }); await down('KeyU', 'u', { ctrlKey: true }); await up('KeyU', 'u', { ctrlKey: true }); await up('ControlLeft', 'Control', {}); await sleep(100);
  await key('KeyO', 'o'); await key('KeyK', 'k'); await key('Enter', 'Enter'); await sleep(500);
  const t2 = fs.readFileSync(`${T}/typed.txt`, 'utf8').split('\n');
  check('Ctrl shortcuts work', t2[2] === 'ok', JSON.stringify(t2[2]));
  // sound: play a tone on the host and look at what the browser receives
  execSync(`python3 -c "import math,struct,wave;w=wave.open('${T}/tone.wav','wb');w.setnchannels(2);w.setsampwidth(2);w.setframerate(48000);w.writeframes(b''.join(struct.pack('<hh',*(2*[int(12000*math.sin(2*math.pi*440*i/48000))])) for i in range(48000*4)))"`);
  const stats = () => page.eval(`(async()=>{let o={p:0,e:0};for(const pc of window.__pcs){if(pc.connectionState!=='connected')continue;(await pc.getStats()).forEach((r)=>{if(r.type==='inbound-rtp'&&r.kind==='audio'){o.p+=r.packetsReceived||0;o.e+=r.totalAudioEnergy||0}})}return o})()`);
  const a0 = await stats(); run('paplay', [`${T}/tone.wav`], 'paplay'); await sleep(3500); const a1 = await stats();
  check('host sound reaches the browser', a1.p - a0.p > 100 && a1.e - a0.e > 0.01, `packets ${a1.p - a0.p}, energy ${(a1.e - a0.e).toFixed(3)}`);
  // right click and scroll, seen by xev
  const xev = run('xev', ['-geometry', '300x200+900+40', '-event', 'button'], 'xev'); await sleep(700);
  await mouse('mouseMoved', 1000, 120); await sleep(150);
  await mouse('mousePressed', 1000, 120, { button: 'right', clickCount: 1, buttons: 2 }); await mouse('mouseReleased', 1000, 120, { button: 'right', clickCount: 1 }); await sleep(200);
  await mouse('mousePressed', 1000, 120, { button: 'middle', clickCount: 1, buttons: 4 }); await mouse('mouseReleased', 1000, 120, { button: 'middle', clickCount: 1 }); await sleep(200);
  await mouse('mouseWheel', 1000, 120, { deltaX: 0, deltaY: 240 }); await sleep(300);
  await mouse('mouseWheel', 1000, 120, { deltaX: 0, deltaY: -120 }); await sleep(500);
  const presses = [...fs.readFileSync(`${T}/xev.log`, 'utf8').matchAll(/ButtonPress event[\s\S]*?button (\d)/g)].map((m) => m[1]).join('');
  check('right and middle click', presses.startsWith('32'), presses);
  check('scroll down and up', /^32(5)+(4)+$/.test(presses), presses);
  // clipboard, both ways, with non-English text
  const sample = 'viewer to host: héllo ✓ 日本';
  const posted = await page.eval(`fetch('/api/clipboard',{method:'POST',headers:{'Content-Type':'application/json','Authorization':'Bearer ${TOKEN}'},body:JSON.stringify({text:${JSON.stringify(sample)}})}).then(r=>r.status+' '+r.url.length)`);
  await sleep(500);
  let got = ''; try { got = x('xclip -selection clipboard -o -t UTF8_STRING'); } catch (e) { got = 'none'; }
  check('clipboard viewer to host', got === sample, `${posted} ${JSON.stringify(got)}`);
  execSync('xclip -selection clipboard -i', { env, input: 'host to viewer: ünï ✓', stdio: ['pipe', 'ignore', 'ignore'] });
  const back = await page.eval(`fetch('/api/clipboard',{headers:{'Authorization':'Bearer ${TOKEN}'}}).then(r=>r.text())`);
  check('clipboard host to viewer', back.includes('host to viewer: ünï ✓'), back.slice(0, 120));
  // typed text (phone keyboards send text, not keys), including characters not on the layout
  await mouse('mouseMoved', 200, 150); await mouse('mousePressed', 200, 150, { button: 'left', clickCount: 1, buttons: 1 }); await mouse('mouseReleased', 200, 150, { button: 'left', clickCount: 1 });
  await sleep(300);
  host.kill('SIGTERM'); await sleep(1500);
  check('host stops cleanly', host.exitCode === 0, `code ${host.exitCode} signal ${host.signalCode}`);
  const host_log = fs.readFileSync(`${T}/host.log`, 'utf8');
  const shot = await page.send('Page.captureScreenshot', { format: 'png' });
  fs.writeFileSync(`${T}/viewer.png`, Buffer.from(shot.data, 'base64'));
  console.log(host_log.split('\n').filter((l) => /error|warn|fail|x11|capture|encoder|audio/i.test(l)).slice(0, 30).join('\n'));
} catch (e) { console.log('ERROR', e.stack); fails++; }
finally {
  if (chrome) await chrome.close();
  for (const c of kids.reverse()) c.kill('SIGTERM');
  await sleep(500);
}
console.log('fails', fails);
if (!fails) fs.rmSync(T, { recursive: true, force: true });
process.exit(fails ? 1 : 0);

import assert from 'node:assert/strict';
import { execFile } from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';
import test from 'node:test';
import { fileURLToPath } from 'node:url';
import { promisify } from 'node:util';

const run = promisify(execFile);
const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const installer = path.join(root, 'client/linux/install.sh');
const onLinux = process.platform === 'linux';

// A throwaway $HOME with a fake browser, host CLI and notifier on PATH.
function sandbox(t) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'farview client '));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  const bin = path.join(dir, 'bin');
  fs.mkdirSync(bin);
  fs.mkdirSync(path.join(dir, 'Desktop'));
  const fake = (name, body) => fs.writeFileSync(path.join(bin, name), `#!/bin/sh\n${body}\n`, { mode: 0o755 });
  fake('google-chrome', 'printf "%s\\n" "$@" > "$HOME/browser.args"');
  fake('tailremote', 'echo "$@" >> "$HOME/wake.args"');
  fake('notify-send', 'exit 0');
  fake('gio', 'exit 0');
  fake('xdg-user-dir', 'echo "$HOME/Desktop"');
  const env = { HOME: dir, PATH: `${bin}:/usr/bin:/bin`, FARVIEW_WAIT: '20', FARVIEW_POLL: '0.2' };
  const read = (file) => fs.readFileSync(path.join(dir, file), 'utf8');
  return {
    dir,
    env,
    read,
    exists: (file) => fs.existsSync(path.join(dir, file)),
    install: (...args) => run('bash', [installer, ...args], { env }),
    launch: (slug, extra = {}) =>
      run(path.join(dir, '.local/share/farview/farview-open.sh'), [slug], { env: { ...env, ...extra } }),
  };
}

const listen = (server, port = 0) => new Promise((resolve) => server.listen(port, '127.0.0.1', resolve));

async function freePort() {
  const probe = net.createServer();
  await listen(probe);
  const { port } = probe.address();
  await new Promise((resolve) => probe.close(resolve));
  return port;
}

test('installer writes a private config and menu and desktop entries', { skip: !onLinux }, async (t) => {
  const box = sandbox(t);
  await box.install('--url', 'HTTP://127.0.0.1:7443/T/ABC234', '--name', 'Desk PC');
  const conf = '.config/farview/desk-pc.conf';
  assert.equal(fs.statSync(path.join(box.dir, conf)).mode & 0o777, 0o600);
  // The QR form is rewritten so the full-screen flag survives the host's redirect.
  assert.match(box.read(conf), /^url=http:\/\/127\.0\.0\.1:7443\/\?token=ABC234$/m);
  const entry = box.read('.local/share/applications/farview-desk-pc.desktop');
  assert.match(entry, /^Name=Desk PC \(Farview\)$/m);
  assert.match(entry, /^Exec=".*farview-open\.sh" desk-pc$/m);
  assert.doesNotMatch(entry, /ABC234/, 'the token stays out of the shortcut');
  assert.equal(box.exists('Desktop/farview-desk-pc.desktop'), true);
  await box.install('--remove', 'Desk PC');
  assert.equal(box.exists(conf), false);
  assert.equal(box.exists('Desktop/farview-desk-pc.desktop'), false);
});

test('installer derives the wake target from a MagicDNS name', { skip: !onLinux }, async (t) => {
  const box = sandbox(t);
  await box.install('--url', 'https://studio.tail1234.ts.net:7443');
  const conf = box.read('.config/farview/studio.conf');
  assert.match(conf, /^wake=studio$/m);
  assert.match(conf, /^profile=.*\/farview\/profile-studio$/m);
});

test('installer rejects addresses that are not plain http(s) URLs', { skip: !onLinux }, async (t) => {
  const box = sandbox(t);
  for (const url of [
    'file:///etc/passwd',
    'https://host.example/" --no-sandbox',
    'https://host.example/$(touch pwned)',
    'https://host.example\n--foo',
    'https://user@host.example/',
  ]) {
    await assert.rejects(box.install('--url', url), undefined, url);
  }
  await assert.rejects(box.install('--url', 'https://ok.example', '--wake', 'a;reboot'));
  assert.equal(box.exists('.config/farview'), false);
});

test('launcher opens an app window straight away when the host answers', { skip: !onLinux }, async (t) => {
  const box = sandbox(t);
  const requests = [];
  const server = http.createServer((req, res) => {
    requests.push(req.url);
    res.end('ok');
  });
  await listen(server);
  t.after(() => server.close());
  const { port } = server.address();
  await box.install('--url', `http://127.0.0.1:${port}/?token=ABC234`, '--name', 'pc', '--wake', 'aa:bb:cc:dd:ee:ff');
  await box.launch('pc');
  const args = box.read('browser.args').trim().split('\n');
  assert.equal(args[0], `--app=http://127.0.0.1:${port}/?token=ABC234&fullscreen=1`);
  assert.ok(args.includes(`--user-data-dir=${box.dir}/.local/share/farview/profile-pc`));
  assert.ok(!args.some((arg) => arg.startsWith('--ozone')), 'X11 session');
  assert.equal(box.exists('wake.args'), false);
  assert.deepEqual(requests, ['/'], 'the probe does not send the token');
});

test('launcher wakes a sleeping host and waits for it, not for its proxy', { skip: !onLinux }, async (t) => {
  const box = sandbox(t);
  const port = await freePort();
  await box.install('--url', `http://127.0.0.1:${port}`, '--name', 'pc', '--wake', 'studio', '--windowed');
  let answers = 0;
  const server = http.createServer((req, res) => {
    // Tailscale Serve answers 502 while the host behind it is still starting.
    res.statusCode = ++answers < 3 ? 502 : 200;
    res.end();
  });
  t.after(() => server.close());
  const timer = setInterval(() => {
    if (box.exists('wake.args') && !server.listening) {
      clearInterval(timer);
      server.listen(port, '127.0.0.1');
    }
  }, 50);
  t.after(() => clearInterval(timer));
  await box.launch('pc', { WAYLAND_DISPLAY: 'wayland-1' });
  assert.equal(box.read('wake.args').split('\n')[0], 'wake studio');
  assert.ok(answers >= 3);
  const args = box.read('browser.args');
  assert.match(args, new RegExp(`^--app=http://127\\.0\\.0\\.1:${port}$`, 'm'));
  assert.match(args, /^--ozone-platform-hint=auto$/m);
});

// Windows PowerShell 5.1 reads a script without a byte-order mark as ANSI.
test('Windows scripts stay ASCII', () => {
  for (const file of ['Install-Farview.ps1', 'Open-Farview.ps1']) {
    const bytes = fs.readFileSync(path.join(root, 'client/windows', file));
    assert.equal(bytes.findIndex((byte) => byte > 127), -1, file);
  }
});

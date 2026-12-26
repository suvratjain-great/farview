// The little of the Chrome DevTools Protocol the benchmark needs, over --remote-debugging-pipe
// so that it also works when Chrome is in another network namespace.
import { spawn } from 'node:child_process';

export async function openChrome(prefix, flags, binary = 'google-chrome') {
  const [cmd, ...rest] = [...prefix, binary, ...flags, '--remote-debugging-pipe', 'about:blank'];
  const child = spawn(cmd, rest, { stdio: ['ignore', 'ignore', 'ignore', 'pipe', 'pipe'], detached: true });
  const [, , , input, output] = child.stdio;
  const pending = new Map();
  let nextId = 0;
  let buffer = '';
  output.setEncoding('utf8');
  output.on('data', (chunk) => {
    buffer += chunk;
    let end;
    while ((end = buffer.indexOf('\0')) >= 0) {
      const msg = JSON.parse(buffer.slice(0, end));
      buffer = buffer.slice(end + 1);
      const wait = pending.get(msg.id);
      if (!wait) continue;
      pending.delete(msg.id);
      clearTimeout(wait.timer);
      if (msg.error) wait.reject(new Error(msg.error.message));
      else wait.resolve(msg.result);
    }
  });
  const call = (method, params = {}, sessionId, timeout = 30000) => new Promise((resolve, reject) => {
    const id = ++nextId;
    const timer = setTimeout(() => {
      pending.delete(id);
      reject(new Error('CDP timeout: ' + method));
    }, timeout);
    pending.set(id, { resolve, reject, timer });
    input.write(JSON.stringify({ id, method, params, sessionId }) + '\0');
  });
  const { targetId } = await call('Target.createTarget', { url: 'about:blank' });
  const { sessionId } = await call('Target.attachToTarget', { targetId, flatten: true });
  const page = {
    send: (method, params, timeout) => call(method, params, sessionId, timeout),
    async eval(expression, timeout) {
      const r = await call('Runtime.evaluate',
        { expression, returnByValue: true, awaitPromise: true }, sessionId, timeout);
      if (r.exceptionDetails) {
        throw new Error(r.exceptionDetails.exception?.description || r.exceptionDetails.text);
      }
      return r.result.value;
    },
  };
  await page.send('Page.enable');
  await page.send('Runtime.enable');
  return {
    page,
    pid: child.pid,
    async close() {
      const gone = new Promise((resolve) => child.once('exit', resolve));
      call('Browser.close', {}, undefined, 3000).catch(() => {});
      const timer = setTimeout(() => {
        try {
          process.kill(-child.pid, 'SIGKILL');
        } catch {}
      }, 4000);
      if (child.exitCode === null) await gone;
      clearTimeout(timer);
    },
  };
}

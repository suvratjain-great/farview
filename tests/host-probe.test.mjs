import assert from 'node:assert/strict';
import test from 'node:test';

import { createHostProbe } from '../web/host-probe.js';

function setup(states) {
  const log = { recovered: 0, probes: 0 };
  let pending = null;
  let visible = true;
  const probe = createHostProbe({
    onRecovered: () => { log.recovered++; },
    probe: async () => {
      log.probes++;
      const next = states.shift();
      if (next === 'down') throw new TypeError('offline');
      return next ?? null;
    },
    isVisible: () => visible,
    schedule: (fn) => (pending = fn),
    cancel: () => { pending = null; },
  });
  const step = async () => {
    const fn = pending;
    pending = null;
    await fn?.();
  };
  return { probe, log, step, idle: () => pending === null, setVisible: (v) => { visible = v; } };
}

test('reconnects once an unreachable host answers again', async () => {
  const s = setup(['down', null, { name: 'pc' }]);
  s.probe.watch('reach');
  await s.step();
  await s.step();
  assert.equal(s.log.recovered, 0);
  await s.step();
  assert.equal(s.log.recovered, 1);
  assert.equal(s.probe.mode, null);
  assert.equal(s.idle(), true);
});

test('after a failed reload, waits for the host to drop before reconnecting again', async () => {
  const s = setup([{}, {}, 'down', {}]);
  s.probe.watch('reach', { afterOutage: true });
  await s.step();
  await s.step();
  await s.step();
  assert.equal(s.log.recovered, 0);
  await s.step();
  assert.equal(s.log.recovered, 1);
});

test('unlock watch waits for Linux and Windows lock reports to clear', async () => {
  for (const locked of [{ sessionLocked: true }, { lastSessionErrorCode: 'session-locked' }]) {
    const s = setup([locked, locked, { name: 'pc' }]);
    s.probe.watch('unlock');
    await s.step();
    await s.step();
    assert.equal(s.log.recovered, 0);
    await s.step();
    assert.equal(s.log.recovered, 1);
  }
});

test('does not probe while hidden and probes at once when woken', async () => {
  const s = setup([{ name: 'pc' }]);
  s.setVisible(false);
  s.probe.watch('reach');
  await s.step();
  assert.equal(s.log.probes, 0);
  s.setVisible(true);
  s.probe.wake();
  await new Promise((resolve) => setImmediate(resolve));
  assert.equal(s.log.recovered, 1);
});

test('stop cancels a probe that is already in flight', async () => {
  const s = setup([{ name: 'pc' }]);
  s.probe.watch('reach');
  const running = s.step();
  s.probe.stop();
  await running;
  assert.equal(s.log.recovered, 0);
  s.probe.wake();
  assert.equal(s.idle(), true);
});

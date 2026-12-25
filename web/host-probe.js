// Watches a host that cannot be used right now (rebooting, asleep, locked) and reports when it
// is worth reconnecting, so the viewer recovers without anyone clicking Reconnect.
const PROBE_INTERVAL_MS = 5000;
const PROBE_TIMEOUT_MS = 4000;

export async function fetchHostState() {
  const response = await fetch('/api/status', {
    cache: 'no-store',
    signal: globalThis.AbortSignal?.timeout?.(PROBE_TIMEOUT_MS),
  });
  if (response.status === 401) return { authRequired: true };
  if (!response.ok) return null;
  return response.json();
}

// Linux reports sessionLocked; Windows reports the capture failure it caused.
const isLocked = (state) =>
  state.sessionLocked === true || state.lastSessionErrorCode === 'session-locked';

export function createHostProbe({
  onRecovered,
  probe = fetchHostState,
  intervalMs = PROBE_INTERVAL_MS,
  isVisible = () => document.visibilityState !== 'hidden',
  schedule = (fn, ms) => setTimeout(fn, ms),
  cancel = (id) => clearTimeout(id),
}) {
  let mode = null;
  let needsOutage = false;
  let timer = null;
  let generation = 0;

  function stop() {
    generation++;
    mode = null;
    cancel(timer);
    timer = null;
  }

  async function tick(current) {
    if (current !== generation) return;
    if (isVisible()) {
      let state = null;
      try {
        state = await probe();
      } catch {}
      if (current !== generation) return;
      if (!state || (mode === 'unlock' && isLocked(state))) needsOutage = false;
      const ready = state && !needsOutage && (mode !== 'unlock' || !isLocked(state));
      if (ready) {
        stop();
        onRecovered();
        return;
      }
    }
    timer = schedule(() => tick(current), intervalMs);
  }

  return {
    get mode() {
      return mode;
    },
    // 'reach': wait for the host to answer. 'unlock': wait for its desktop to be unlocked.
    // afterOutage: a reload already failed, so wait to see the host go away (or stay locked) first.
    watch(nextMode, { afterOutage = false } = {}) {
      stop();
      mode = nextMode;
      needsOutage = afterOutage;
      const current = generation;
      timer = schedule(() => tick(current), intervalMs);
    },
    stop,
    // Probe now, for example when the window becomes visible again.
    wake() {
      if (!mode) return;
      cancel(timer);
      tick(++generation);
    },
  };
}

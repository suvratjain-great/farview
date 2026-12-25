// Full-screen keyboard capture: routes system shortcuts (Alt+Tab, the Windows/Super key,
// Ctrl+W, Ctrl+T, Esc, ...) to the remote machine through the Keyboard Lock API.
import { t } from './i18n.js';

// Local way out that never reaches the host. Holding Esc also works (the browser enforces it).
export function isReleaseChord(event) {
  return Boolean(
    event.code === 'KeyQ' && event.ctrlKey && event.altKey && event.shiftKey && !event.metaKey,
  );
}

export function canLockKeyboard(win = globalThis.window) {
  return typeof win?.navigator?.keyboard?.lock === 'function';
}

export function installKeyboardCapture({
  doc = document,
  win = window,
  viewer,
  stage,
  connection,
  releaseAll,
  showToast,
  touchViewer = false,
  fullscreenOnClick = false,
}) {
  let locked = false;
  let epoch = 0;
  let wantsFirstClick = Boolean(fullscreenOnClick && !touchViewer && doc.fullscreenEnabled);
  let hintShown = false;

  const toast = (key, ms) => {
    // Touch devices have no system shortcuts to capture.
    if (!touchViewer) showToast?.(t(key), ms);
  };
  const unavailableKey = () =>
    win.isSecureContext === false ? 'capture.needsHttps' : 'capture.unavailable';

  async function onFullscreenChange() {
    const current = ++epoch;
    const keyboard = win.navigator?.keyboard;
    if (!doc.fullscreenElement) {
      locked = false;
      keyboard?.unlock?.();
      releaseAll?.();
      return;
    }
    wantsFirstClick = false;
    if (!canLockKeyboard(win)) {
      toast(unavailableKey(), 6000);
      return;
    }
    try {
      await keyboard.lock();
    } catch {
      if (current === epoch) toast(unavailableKey(), 6000);
      return;
    }
    if (current !== epoch || !doc.fullscreenElement) return;
    locked = true;
    toast('capture.on', 5000);
  }

  function onKeyDown(event) {
    if (!doc.fullscreenElement) return;
    if (isReleaseChord(event)) {
      event.preventDefault();
      event.stopImmediatePropagation();
      releaseAll?.();
      doc.exitFullscreen?.()?.catch?.(() => {});
      return;
    }
    // Holding Esc is how the user leaves; do not auto-repeat it into the remote desktop.
    if (locked && event.code === 'Escape' && event.repeat) {
      event.preventDefault();
      event.stopImmediatePropagation();
    }
  }

  function onMouseDown(event) {
    if (!wantsFirstClick || doc.fullscreenElement || event.button !== 0) return;
    if (connection && !connection.hidden) return;
    if (event.target !== stage && !stage.contains?.(event.target)) return;
    wantsFirstClick = false;
    // This click only enters full screen; it is not forwarded to the host.
    event.preventDefault();
    event.stopImmediatePropagation();
    stage.focus?.({ preventScroll: true });
    viewer.requestFullscreen?.()?.catch?.(() => {});
  }

  doc.addEventListener('fullscreenchange', onFullscreenChange);
  // Capture phase: run before the handlers that forward input to the host.
  win.addEventListener('keydown', onKeyDown, true);
  win.addEventListener('mousedown', onMouseDown, true);

  return {
    get locked() {
      return locked;
    },
    onFirstFrame() {
      if (!wantsFirstClick || hintShown) return;
      hintShown = true;
      toast('capture.clickToStart', 8000);
    },
  };
}

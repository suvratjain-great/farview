import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

import { installKeyboardCapture, isReleaseChord } from '../web/keyboard-capture.js';

const tick = () => new Promise((resolve) => setImmediate(resolve));

function target() {
  const listeners = {};
  return {
    addEventListener: (type, fn) => (listeners[type] ??= []).push(fn),
    emit(type, props = {}) {
      const event = {
        type,
        prevented: false,
        stopped: false,
        preventDefault() { this.prevented = true; },
        stopImmediatePropagation() { this.stopped = true; },
        ...props,
      };
      for (const fn of listeners[type] || []) fn(event);
      return event;
    },
  };
}

function setup({ keyboard = 'ok', secure = true, ...options } = {}) {
  const log = { locks: 0, unlocks: 0, releases: 0, exits: 0, fullscreen: 0, toasts: [] };
  const doc = Object.assign(target(), {
    fullscreenEnabled: true,
    fullscreenElement: null,
    exitFullscreen: async () => { log.exits++; },
  });
  const win = Object.assign(target(), {
    isSecureContext: secure,
    navigator: keyboard === 'none' ? {} : {
      keyboard: {
        lock: async () => {
          log.locks++;
          if (keyboard === 'reject') throw new Error('nope');
        },
        unlock: () => { log.unlocks++; },
      },
    },
  });
  const stage = { focus() {}, contains: (node) => node === stage };
  const connection = { hidden: true };
  const viewer = { requestFullscreen: async () => { log.fullscreen++; } };
  const capture = installKeyboardCapture({
    doc, win, viewer, stage, connection,
    releaseAll: () => { log.releases++; },
    showToast: (message) => log.toasts.push(message),
    ...options,
  });
  const enter = async () => { doc.fullscreenElement = viewer; doc.emit('fullscreenchange'); await tick(); };
  const leave = async () => { doc.fullscreenElement = null; doc.emit('fullscreenchange'); await tick(); };
  return { log, doc, win, stage, connection, capture, enter, leave };
}

test('full screen locks the keyboard and leaving releases every held key', async () => {
  const s = setup();
  await s.enter();
  assert.equal(s.log.locks, 1);
  assert.equal(s.capture.locked, true);
  assert.match(s.log.toasts[0], /Ctrl\+Alt\+Shift\+Q/);
  await s.leave();
  assert.equal(s.capture.locked, false);
  assert.equal(s.log.unlocks, 1);
  assert.equal(s.log.releases, 1);
});

test('unsupported, insecure and refused keyboard lock degrade with an explanation', async () => {
  for (const [options, pattern] of [
    [{ keyboard: 'none' }, /cannot capture/],
    [{ keyboard: 'none', secure: false }, /needs HTTPS/],
    [{ keyboard: 'reject' }, /cannot capture/],
  ]) {
    const s = setup(options);
    await s.enter();
    assert.equal(s.capture.locked, false);
    assert.match(s.log.toasts.at(-1), pattern);
    await s.leave();
    assert.equal(s.log.releases, 1);
  }
});

test('Ctrl+Alt+Shift+Q leaves full screen and never reaches the host', async () => {
  const s = setup();
  const chord = { code: 'KeyQ', ctrlKey: true, altKey: true, shiftKey: true };
  assert.equal(isReleaseChord(chord), true);
  assert.equal(isReleaseChord({ ...chord, shiftKey: false }), false);
  assert.equal(s.win.emit('keydown', chord).stopped, false, 'ignored outside full screen');
  await s.enter();
  const event = s.win.emit('keydown', chord);
  assert.equal(event.prevented && event.stopped, true);
  assert.equal(s.log.exits, 1);
  assert.equal(s.log.releases, 1);
});

test('held Escape is sent once while captured; other repeats pass through', async () => {
  const s = setup();
  await s.enter();
  assert.equal(s.win.emit('keydown', { code: 'Escape', repeat: false }).stopped, false);
  assert.equal(s.win.emit('keydown', { code: 'Escape', repeat: true }).stopped, true);
  assert.equal(s.win.emit('keydown', { code: 'Backspace', repeat: true }).stopped, false);
});

test('shortcut launches go full screen on the first click only, without forwarding it', () => {
  const s = setup({ fullscreenOnClick: true });
  s.connection.hidden = false;
  assert.equal(s.win.emit('mousedown', { button: 0, target: s.stage }).stopped, false, 'overlay visible');
  s.connection.hidden = true;
  assert.equal(s.win.emit('mousedown', { button: 2, target: s.stage }).stopped, false, 'right click');
  assert.equal(s.win.emit('mousedown', { button: 0, target: {} }).stopped, false, 'outside the stage');
  s.capture.onFirstFrame();
  s.capture.onFirstFrame();
  assert.equal(s.log.toasts.length, 1);
  assert.equal(s.win.emit('mousedown', { button: 0, target: s.stage }).stopped, true);
  assert.equal(s.log.fullscreen, 1);
  assert.equal(s.win.emit('mousedown', { button: 0, target: s.stage }).stopped, false);
  assert.equal(s.log.fullscreen, 1);
});

test('plain page loads never take over the first click', () => {
  const s = setup();
  assert.equal(s.win.emit('mousedown', { button: 0, target: s.stage }).stopped, false);
});

// Every system key the capture forwards must be injectable by both hosts.
test('captured system keys are understood by the Linux and Windows hosts', () => {
  const read = (path) => fs.readFileSync(new URL(path, import.meta.url), 'utf8');
  const hosts = {
    linux: read('../linux/src/tr_input_keyboard.c'),
    windows: read('../windows/host/rtc/Input.cpp'),
  };
  const named = [
    'Escape', 'Tab', 'MetaLeft', 'MetaRight', 'AltLeft', 'AltRight', 'ControlLeft', 'ControlRight',
    'ShiftLeft', 'ShiftRight', 'CapsLock', 'ContextMenu', 'PrintScreen', 'Pause', 'ScrollLock',
    'NumLock', 'Insert', 'Delete', 'Home', 'End', 'PageUp', 'PageDown',
    'ArrowUp', 'ArrowDown', 'ArrowLeft', 'ArrowRight', 'Space', 'Enter', 'Backspace',
    'IntlBackslash', 'NumpadEnter',
  ];
  for (const [name, source] of Object.entries(hosts)) {
    for (const code of named) assert.ok(source.includes(`"${code}"`), `${name} host lacks ${code}`);
    // Letters, digits and F1-F24 are decoded by prefix.
    for (const prefix of ['"Key"', '"Digit"', "'F'"]) {
      assert.ok(source.includes(prefix), `${name} host lacks ${prefix}`);
    }
  }
});

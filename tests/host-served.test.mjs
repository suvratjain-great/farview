import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

import { I18N_VERSION, localizeError, setLocale, t } from '../web/i18n.js';
import { unlockMessage } from '../web/panels.js';

const WEB = new URL('../web/', import.meta.url);

test('the web app names no upstream server', () => {
  const files = fs.readdirSync(WEB, { recursive: true })
    .filter((name) => /\.(js|html|css|json|webmanifest|svg)$/.test(name));
  assert.ok(files.length > 20);
  for (const name of files) {
    const text = fs.readFileSync(new URL(name, WEB), 'utf8');
    assert.doesNotMatch(text, /tailremote\.com|apple-itunes-app/i, name);
  }
});

test('language packs come from the host that served the page', async () => {
  const requested = [];
  const realFetch = globalThis.fetch;
  globalThis.fetch = async (url) => {
    requested.push(String(url));
    return { ok: true, json: async () => ({ 'unlock.submit': 'Entsperren' }) };
  };
  try {
    assert.equal(await setLocale('de'), true);
    assert.deepEqual(requested, [`/i18n/de.json?v=${I18N_VERSION}`]);
    assert.equal(t('unlock.submit'), 'Entsperren');
  } finally {
    globalThis.fetch = realFetch;
    await setLocale('en');
  }
});

test('a host that is still locking after start-up is explained', () => {
  assert.equal(localizeError('raw', 'boot-locking', 503), t('conn.hostStarting'));
});

test('a refused password says why, but a wrong one only marks the field', () => {
  const refusal = (status, code, message = 'from the host') => ({ status, code, message });
  assert.equal(unlockMessage(refusal(403, 'unlock-unavailable'), 'http:'), t('unlock.needsHttps'));
  assert.equal(unlockMessage(refusal(403, 'unlock-unavailable'), 'https:'), 'from the host');
  assert.equal(unlockMessage(refusal(409, 'unlock-unavailable'), 'http:'), 'from the host');
  assert.equal(unlockMessage(refusal(429, 'unlock-limited'), 'http:'), 'from the host');
  assert.equal(unlockMessage(refusal(503, 'unlock-failed'), 'https:'), 'from the host');
  assert.equal(unlockMessage(refusal(503, 'boot-locking'), 'https:'), 'from the host');
  assert.equal(unlockMessage(refusal(401, 'unlock-incorrect'), 'https:'), '');
});

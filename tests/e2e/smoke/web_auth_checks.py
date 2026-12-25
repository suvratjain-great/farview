"""Direct Network access code checks in headless Chrome."""

import base64
import json
import os
import threading
import time
from pathlib import Path

from .cdp import CDPClient
from .web_harness import Diagnostics, SmokeHTTPHandler


CODE = '0123456789ABCDEFGHJKMNPQRS'  # 26 characters, as the host generates.
CUSTOM = 'abcdef0123456789' * 4


class AuthSmokeHTTPHandler(SmokeHTTPHandler):
    auth_active = False
    auth_accepted = False
    auth_requests = []
    auth_gate = threading.Event()
    auth_seen = threading.Event()

    def do_GET(self):
        if self.path == '/api/status' and self.auth_active and not self.auth_accepted:
            self._send_json({'authRequired': True}, 401)
            return
        super().do_GET()

    def do_POST(self):
        if self.path == '/api/auth':
            body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            token = body['token']
            self.auth_requests.append(token)
            self.auth_seen.set()
            self.auth_gate.wait(10)
            accepted = token.replace('-', '').replace(' ', '').upper() == CODE or token == CUSTOM
            type(self).auth_accepted = accepted
            self._send_json({} if self.auth_accepted else {'error': 'Invalid access token'},
                            200 if self.auth_accepted else 401)
            return
        super().do_POST()


def run_auth_checks(ws_url, url, handler):
    handler.auth_active = True
    handler.auth_gate.clear()
    handler.auth_seen.clear()
    cdp = CDPClient(ws_url, timeout=15, handshake_timeout=15)
    target = cdp.call('Target.createTarget', {'url': 'about:blank'})['targetId']
    session = cdp.call('Target.attachToTarget', {'targetId': target, 'flatten': True})['sessionId']
    cdp.call('Page.enable', session_id=session)
    diag = Diagnostics()
    cdp.on_event(diag.handle_event)
    cdp.call('Runtime.enable', session_id=session)
    cdp.call('Network.enable', session_id=session)

    def js(expression):
        return cdp.evaluate(expression, session)

    def wait(expression):
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            if js(expression):
                return
            time.sleep(.03)
        raise AssertionError(f'Access code timeout: {expression}')

    def key(name):
        for kind in ('keyDown', 'keyUp'):
            cdp.call('Input.dispatchKeyEvent', {'type': kind, 'key': name}, session_id=session)

    def type_text(text):
        for char in text:
            cdp.call('Input.insertText', {'text': char}, session_id=session)

    def paste(text):
        js("(() => { const data = new DataTransfer(); data.setData('text/plain', " + json.dumps(text) +
           "); document.activeElement.dispatchEvent(new ClipboardEvent('paste', {clipboardData: data, bubbles: true, cancelable: true})); })()")

    def auth_design():
        assert js("""(() => {
          const title = document.getElementById('connectionTitle');
          const card = document.querySelector('.connectionCard');
          const form = document.getElementById('authForm');
          return title.textContent === 'Access code' &&
            [...card.querySelectorAll('*')].filter(e => e.checkVisibility() && e.textContent.trim() === 'Access code').length === 1 &&
            !document.querySelector('.connectionBadge').checkVisibility() &&
            !document.querySelector('.alertIcon').checkVisibility() &&
            getComputedStyle(card).borderColor === 'rgba(255, 255, 255, 0.16)' &&
            form.querySelector('.authCode').getAttribute('aria-labelledby') === title.id &&
            [...form.querySelectorAll('input')].every(c => c.getAttribute('aria-describedby') === 'connectionTitle authError');
        })()"""), 'Access code title, badge, card, or accessible label'

    def screen(name, width=1280, height=800):
        cdp.call('Emulation.setDeviceMetricsOverride', {
            'width': width, 'height': height, 'deviceScaleFactor': 1, 'mobile': width < 500,
        }, session_id=session)
        cdp.call('Emulation.setEmulatedMedia', {'features': [
            {'name': 'prefers-color-scheme', 'value': 'dark'},
            {'name': 'prefers-reduced-motion', 'value': 'reduce'},
        ]}, session_id=session)
        js('document.fonts.ready.then(() => new Promise(r => requestAnimationFrame(() => requestAnimationFrame(r))))')
        assert js("""(() => {
          const card = document.querySelector('.connectionCard').getBoundingClientRect();
          const input = document.getElementById('authToken').getBoundingClientRect();
          return card.x >= 0 && card.right <= innerWidth && card.bottom <= innerHeight &&
            input.x >= card.x && input.right <= card.right && input.width >= 200 && input.height >= 44;
        })()"""), name
        assert js("getComputedStyle(document.querySelector('.authCode')).animationName === 'none'")
        auth_design()
        folder = os.environ.get('WEB_SMOKE_SCREEN_DIR')
        if folder and name in ('desktop-dark', 'desktop-dark-error', 'mobile-dark'):
            path = Path(folder)
            path.mkdir(parents=True, exist_ok=True)
            data = cdp.call('Page.captureScreenshot', {'format': 'png'}, session_id=session)['data']
            (path / (name + '.png')).write_bytes(base64.b64decode(data))

    def open_auth():
        handler.auth_accepted = False
        cdp.call('Page.navigate', {'url': url}, session_id=session)
        wait("document.getElementById('authForm')?.hidden === false && document.activeElement.id === 'authToken'")

    value = "document.getElementById('authToken').value"
    hidden = "document.getElementById('authForm').hidden"
    rejected = ("document.getElementById('authError').hidden && "
                "document.getElementById('authForm').classList.contains('invalid')")

    def insert(text):
        cdp.call('Input.insertText', {'text': text}, session_id=session)

    try:
        open_auth()
        assert js("document.querySelectorAll('.authCode input').length === 1 && !document.getElementById('authSubmit')")
        # Served over plain http here, so the warning must be on screen.
        assert js("document.getElementById('authUnencrypted').checkVisibility()")
        screen('desktop-dark-empty')
        type_text(CODE[:10].lower())
        assert js(value + ' === ' + json.dumps(CODE[:10].lower()))
        assert not handler.auth_requests, 'A partial code must not be sent'
        screen('desktop-dark-partial')
        type_text(CODE[10:].lower())
        wait("document.getElementById('authForm').classList.contains('pending')")
        screen('desktop-dark-full')
        js("document.getElementById('authForm').requestSubmit(); document.getElementById('authForm').requestSubmit()")
        assert handler.auth_seen.wait(5), 'Missing auth request'
        assert handler.auth_requests == [CODE.lower()], handler.auth_requests
        handler.auth_gate.set()
        wait(hidden)
        grouped = '-'.join(CODE[i:i + 4] for i in range(0, len(CODE), 4))
        for text, sent in ((grouped, grouped), (f'http://192.168.1.5:7444/t/{CODE}', CODE),
                           (f'HTTP://192.168.1.5:7444/T/{CODE}', CODE),
                           (f'http://192.168.1.5:7444/?token={CUSTOM}', CUSTOM)):
            open_auth()
            before = len(handler.auth_requests)
            insert(text)
            if sent == CUSTOM:
                key('Enter')
                js("document.getElementById('authForm').hidden || document.getElementById('authForm').requestSubmit()")
            wait(hidden)
            assert handler.auth_requests[before:] == [sent], handler.auth_requests[before:]
        open_auth()
        before = len(handler.auth_requests)
        for text in ('a', 'ab'):
            cdp.call('Input.imeSetComposition', {
                'text': text, 'selectionStart': len(text), 'selectionEnd': len(text),
            }, session_id=session)
            assert len(handler.auth_requests) == before
        insert(CODE)
        wait(hidden)
        open_auth()
        insert('X' * 26)
        wait(rejected)
        assert js("document.getElementById('authToken').getAttribute('aria-invalid') === 'true' && " +
                  value + " === 'X'.repeat(26) && !document.getElementById('authForm').classList.contains('pending') && " +
                  "document.activeElement.id === 'authToken'")
        cdp.call('Emulation.setEmulatedMedia', {'features': [
            {'name': 'prefers-reduced-motion', 'value': 'no-preference'},
        ]}, session_id=session)
        assert js("getComputedStyle(document.querySelector('.authCode')).animationName === 'authShake'")
        screen('desktop-dark-error')
        before = len(handler.auth_requests)
        # The rejected code is selected: typing replaces it and clears the error.
        type_text('a')
        assert js("document.getElementById('authError').hidden && !document.getElementById('authForm').classList.contains('invalid')")
        assert js(value + " === 'a'")
        assert len(handler.auth_requests) == before
        open_auth()
        type_text('abc')
        screen('desktop-dark')
        screen('mobile-dark', 390, 844)
        with diag.lock:
            unexpected = [error for error in diag.http_errors
                          if error not in (f'HTTP 401 {url}api/status', f'HTTP 401 {url}api/auth')]
            assert not (diag.console_errors or diag.page_errors or unexpected), (
                diag.console_errors, diag.page_errors, unexpected)
        print('web_smoke.py: access code typing, share links, submit, rejection, IME, warning, design, layout PASS')
    finally:
        handler.auth_active = False
        handler.auth_gate.set()
        cdp.call('Target.closeTarget', {'targetId': target})
        cdp.close()
